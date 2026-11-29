/**
 * Diagnostics stage: renders the pages a sync touches with payload-markdown's headless renderer
 * (the same settings the docs pages use: the plugin defaults for the docs collection plus
 * `sync.diagnostics.renderer`), collects what the renderer reports, and checks links and
 * anchors against the routes the docs set will have after the sync.
 *
 * Scope: a `changed` check renders the pages this sync creates or changes. It becomes a `full`
 * check (every page) when the client asks (`checks.full`, ignored for pull-request tokens unless
 * allowed), when strict checks apply (a strict verdict needs every page), and when the sync can
 * break links in pages it does not change: a page or asset route disappears or moves, or a
 * changed page loses a heading id.
 *
 * Cost: every request has a render budget (time and pages; changed pages go first), and one
 * server process runs one diagnostics stage at a time, yielding to the event loop between pages.
 *
 * A failure of the check itself is a diagnostic (`source: 'sync'`), never a silent skip and
 * never an exception out of this stage.
 *
 * References: every page renders with a `resolve.ref` that answers `:ref` targets its page does
 * not have from the outlines of the other pages (this sync's renders, or the stored outline of a
 * page this sync does not change) and then from the stored outlines of the site's other docs sets.
 * A target nothing has stays payload-markdown's `unresolved-ref`, a warning like a broken link,
 * so strict checks fail on it. The outlines of the pages rendered here are handed to apply
 * (`outlines`), which stores them on the docs records.
 */
import type { DocsLinkDocsSet } from '../../routing/docsLinks.js'
import type {
  DocsSyncDiagnostic,
  DocsSyncDiagnosticsReport,
  DocsSyncDiagnosticsScope,
} from '../../sync/diagnostics.js'
import type { DocsAnchorPage, DocsAnchorSource, DocsRenderedAnchors } from '../../sync/linkCheck.js'
import type { ValidatedDocsManifestFile } from '../../sync/manifest.js'
import type { SyncContext } from './context.js'
import type { SyncPlan } from './plan.js'
import type { PayloadMarkdownRenderModule } from './renderer.js'

import { findAllDocsSets } from '../../payload/index.js'
import { notArchivedWhere } from '../../payload/visibility.js'
import { type DocsReferencePage, matchDocsReference, toResolvedReference } from '../../references/match.js'
import {
  type DocsOutline,
  type DocsOutlineKinds,
  docsOutlineKindsFromSpec,
  parseDocsOutline,
  toDocsOutline,
} from '../../references/outline.js'
import { stripIndexScopes } from '../../references/setIndex.js'
import { toMarkdownRendererOptions } from '../../rendererOptions.js'
import { rewritePayloadMarkdownDocsLinksWithMap } from '../../routing/docsLinks.js'
import {
  buildSyncDiagnosticsReport,
  isStrictFailure,
  toDiagnosticSeverity,
} from '../../sync/diagnostics.js'
import {
  checkDocsPageLinks,
  collectHtmlIds,
  createDocsLinkIndex,
  createHeadingAnchorSource,
  renderedIdsAnchorSource,
} from '../../sync/linkCheck.js'
import { loadPayloadMarkdownRender } from './renderer.js'
import { logSyncFailure, rejectSync } from './respond.js'

/** Default render budget per request. */
export const DEFAULT_DIAGNOSTICS_MAX_RENDER_MS = 15_000
export const DEFAULT_DIAGNOSTICS_MAX_PAGES = 500

type RenderedPage = {
  file: ValidatedDocsManifestFile
  links: Array<{ kind: string; url: string }>
  markdown: string
  page: DocsAnchorPage
  rewrites: ReturnType<typeof rewritePayloadMarkdownDocsLinksWithMap>['rewrites']
}

/** Strict checks apply: asked for by the client (`checks.strict`) or set on the docs set. */
export const isStrictSync = ({ manifest, source }: Pick<SyncContext, 'manifest' | 'source'>): boolean =>
  manifest.checks.strict || source.docsSet.strictChecks === true

/** A GitHub OIDC token minted for a pull request (`pull_request`, `pull_request_target`, `refs/pull/*`). */
export const isPullRequestIdentity = ({ identity }: Pick<SyncContext, 'identity'>): boolean => {
  const claims = identity.oidcClaims

  return Boolean(claims) && (/^pull_request/.test(claims?.event_name ?? '') || /^refs\/pull\//.test(claims?.ref ?? ''))
}

/** A page or asset route this sync removes or moves, so unchanged pages may now link to nothing. */
const removesOrMovesRoutes = ({ assetPlan, plan }: SyncPlan): boolean =>
  plan.archive.length > 0 ||
  plan.delete.length > 0 ||
  plan.draft.length > 0 ||
  assetPlan.archive.length > 0 ||
  assetPlan.delete.length > 0 ||
  plan.update.some((change) => change.current && change.desired && change.current.route !== change.desired.route) ||
  assetPlan.update.some((change) => change.current?.route !== change.desired?.route)

const toDocsLinkDocsSet = ({ source }: SyncContext): DocsLinkDocsSet => ({
  productRoute: source.docsSet.productRoute,
  routeBase: source.docsSet.routeBase,
  routeMode: source.docsSet.routeMode,
})

/** Pages that are live after the sync, and the non-page routes (assets) that will be served. */
const collectTargets = (context: SyncContext, syncPlan: SyncPlan) => {
  const { manifest, policy } = context
  const pages: DocsAnchorPage[] = manifest.files.map((file) => ({
    content: file.content,
    path: file.path,
    route: file.route,
  }))
  const routes = manifest.assets.flatMap((asset) => (asset.route ? [asset.route] : []))

  // `ignore` leaves docs and assets the manifest no longer has in place.
  if (policy.deleteBehavior === 'ignore') {
    const manifestPaths = new Set(manifest.files.map((file) => file.path))
    const manifestAssetPaths = new Set(manifest.assets.map((asset) => asset.path))

    for (const record of syncPlan.existingDocs) {
      if (!manifestPaths.has(record.sourcePath) && record.archived !== true && record.route) {
        pages.push({ content: record.content ?? '', path: record.sourcePath, route: record.route })
      }
    }

    for (const record of syncPlan.existingAssets) {
      if (!manifestAssetPaths.has(record.sourcePath) && record.archived !== true && record.route) {
        routes.push(record.route)
      }
    }
  }

  return { pages, routes }
}

const changedPaths = ({ existingDocs, plan }: SyncPlan): Set<string> => {
  const archived = new Set(
    existingDocs.filter((record) => record.archived === true).map((record) => record.sourcePath),
  )

  return new Set([
    ...plan.create.map((change) => change.sourcePath),
    // Restored from the archive: live again, so checked like a new page.
    ...plan.unchanged.filter((change) => archived.has(change.sourcePath)).map((change) => change.sourcePath),
    ...plan.update.map((change) => change.sourcePath),
  ])
}

type ForeignDocsSet = Awaited<ReturnType<typeof findAllDocsSets>>[number]

/** The site's other (published) docs sets. */
const findForeignDocsSets = async ({ options, payload, req, source }: SyncContext): Promise<ForeignDocsSet[]> => {
  if (!options.docsSetsEnabled) {
    return []
  }

  try {
    const sets = await findAllDocsSets({
      collectionSlug: options.docsSetsCollectionSlug,
      docsGroupsCollectionSlug: options.docsGroupsCollectionSlug,
      payload,
    })

    return sets.filter((set) => String(set.id) !== String(source.docsSet.id))
  } catch (error) {
    logSyncFailure(req, error, 'Docs sync diagnostics could not list the other docs sets.')

    return []
  }
}

/** Route bases of the site's other docs sets; links into them are not checked. */
const toForeignRouteBases = (sets: ForeignDocsSet[]): string[] =>
  sets.flatMap((set) => [set.routeBase, ...(set.routeMode === 'product-nested' ? [set.productRoute] : [])])

/** Published pages of the other docs sets that have a stored outline, for cross-set `:ref`. */
const findForeignReferencePages = async (
  { options, payload, req }: SyncContext,
  sets: ForeignDocsSet[],
): Promise<DocsReferencePage[]> => {
  if (sets.length === 0 || !options.docsEnabled) {
    return []
  }

  try {
    const result = await payload.find({
      collection: options.docsCollectionSlug,
      depth: 0,
      draft: false,
      overrideAccess: true,
      pagination: false,
      select: { docsSet: true, outline: true, route: true, title: true },
      where: { and: [{ docsSet: { in: sets.map((set) => set.id) } }, notArchivedWhere()] },
    } as Parameters<typeof payload.find>[0])
    const order = new Map(sets.map((set, index) => [String(set.id), index]))

    return (result.docs as Array<Record<string, unknown>>)
      .flatMap((doc): DocsReferencePage[] => {
        const outline = parseDocsOutline(doc.outline)
        const docsSet = doc.docsSet as { id?: unknown } | number | string | undefined
        const docsSetId = typeof docsSet === 'object' && docsSet !== null ? docsSet.id : docsSet

        return outline && typeof doc.route === 'string' && outline.entries.length > 0
          ? [{ docsSetId: String(docsSetId), outline, route: doc.route, ...(typeof doc.title === 'string' ? { title: doc.title } : {}) }]
          : []
      })
      .sort(
        (first, second) =>
          (order.get(first.docsSetId ?? '') ?? 0) - (order.get(second.docsSetId ?? '') ?? 0) ||
          (first.route < second.route ? -1 : first.route > second.route ? 1 : 0),
      )
  } catch (error) {
    logSyncFailure(req, error, 'Docs sync diagnostics could not read the outlines of the other docs sets.')

    return []
  }
}

/** Kinds as the renderer knows them (site kinds included), or payload-markdown's built-in ones. */
const readOutlineKinds = (render: PayloadMarkdownRenderModule, docs: unknown): DocsOutlineKinds => {
  try {
    return docsOutlineKindsFromSpec(render.getDirectiveSpec?.(docs && typeof docs === 'object' ? { docs } : {}))
  } catch {
    return docsOutlineKindsFromSpec(undefined)
  }
}

/** Pages with a `:ref` render after the others, so their references find fresh outlines. */
const hasRefs = (file: ValidatedDocsManifestFile): boolean => file.content.includes(':ref[')

let queue: Promise<unknown> = Promise.resolve()

/** One diagnostics stage at a time per process: later requests wait (they are not rejected). */
const runExclusive = <T>(work: () => Promise<T>): Promise<T> => {
  const run = queue.then(work, work)

  queue = run.catch(() => undefined)

  return run
}

const yieldToEventLoop = (): Promise<void> => new Promise((resolve) => setImmediate(resolve))

const RENDER_FAILED_MESSAGE = 'payload-markdown could not render this page. See the server log.'

const checkSyncDiagnosticsNow = async (
  context: SyncContext,
  syncPlan: SyncPlan,
  outlines: Map<string, DocsOutline>,
): Promise<DocsSyncDiagnosticsReport> => {
  const { manifest, options, req, source } = context
  const config = options.diagnostics === false ? undefined : options.diagnostics
  const strict = isStrictSync(context)
  const total = manifest.files.length
  const ignored: string[] = []
  const diagnostics: DocsSyncDiagnostic[] = []
  let fullRequested = manifest.checks.full

  if (fullRequested && isPullRequestIdentity(context) && config?.allowFullCheckFromPullRequests !== true) {
    fullRequested = false
    ignored.push('checks.full')
    diagnostics.push({
      code: 'full_check_ignored',
      message:
        'This server ignores --full-check from pull-request tokens (sync.diagnostics.allowFullCheckFromPullRequests), so only changed pages were checked.',
      severity: 'info',
      source: 'sync',
    })
  }

  const requestedScope: DocsSyncDiagnosticsScope =
    strict || fullRequested || removesOrMovesRoutes(syncPlan) ? 'full' : 'changed'

  if (options.diagnostics === false) {
    return buildSyncDiagnosticsReport({
      diagnostics: strict
        ? [
            {
              code: 'diagnostics_disabled',
              message:
                'Strict checks were requested, but this server has sync diagnostics turned off (sync.diagnostics: false).',
              severity: 'error',
              source: 'sync',
            },
          ]
        : [],
      ignored,
      pages: { checked: 0, total },
      scope: requestedScope,
      status: 'disabled',
      strict,
    })
  }

  const loadResult = await loadPayloadMarkdownRender()

  if (!loadResult.ok) {
    if (loadResult.firstFailure) {
      logSyncFailure(req, loadResult.error, 'Docs sync diagnostics could not load payload-markdown/render.')
    }

    return buildSyncDiagnosticsReport({
      diagnostics: [
        ...diagnostics,
        {
          code: 'diagnostics_unavailable',
          message:
            'payload-markdown/render could not be loaded (payload-markdown 1.8.1 or later is required), so no page was checked. See the server log.',
          severity: 'error',
          source: 'sync',
        },
      ],
      ignored,
      pages: { checked: 0, total },
      scope: requestedScope,
      status: 'failed',
      strict,
    })
  }

  const render: PayloadMarkdownRenderModule = loadResult.module
  const maxRenderMs = config?.budget?.maxRenderMs ?? DEFAULT_DIAGNOSTICS_MAX_RENDER_MS
  const maxPages = config?.budget?.maxPages ?? DEFAULT_DIAGNOSTICS_MAX_PAGES
  let spentMs = 0
  let renders = 0
  const budgetLeft = () => spentMs < maxRenderMs && renders < maxPages

  const docsSet = toDocsLinkDocsSet(context)
  const rendererOptions = toMarkdownRendererOptions(config?.renderer)
  const renderConfig = {
    collectionSlug: options.docsCollectionSlug,
    scope: 'field' as const,
    // The Payload instance: payload-markdown reads its plugin settings (and appearance palettes)
    // from it, exactly as the docs page renderer does for this collection.
    settings: req.payload,
    ...rendererOptions,
  }
  const hostResolve = (rendererOptions.resolve ?? {}) as { ref?: (target: string) => unknown }
  const kinds = readOutlineKinds(render, rendererOptions.docs)
  const rendered: RenderedPage[] = []
  const renderedPaths = new Set<string>()
  const changed = changedPaths(syncPlan)
  const existingByPath = new Map(syncPlan.existingDocs.map((record) => [record.sourcePath, record]))

  /** The outline of a manifest page: rendered in this sync, or stored for a page it leaves as is. */
  const outlineOf = (file: ValidatedDocsManifestFile): DocsOutline | undefined => {
    const fresh = outlines.get(file.path)

    if (fresh || changed.has(file.path)) {
      return fresh
    }

    const record = existingByPath.get(file.path)

    return record && record.content === file.content ? record.outline : undefined
  }

  // Exclusive time per render: a render that waits on another (a reference lookup that renders a
  // page for its outline) does not count that page twice.
  const childTimes: number[] = []

  /** Renders one body; keeps only what the checks need (never the HTML). */
  const renderBody = async (markdown: string, overrides: Record<string, unknown> = {}) => {
    const started = performance.now()

    renders++
    childTimes.push(0)

    try {
      const result = await render.renderMarkdown(markdown, { ...renderConfig, ...overrides })

      return {
        anchors: { headings: result.headings, ids: collectHtmlIds(typeof result.html === 'string' ? result.html : '') },
        diagnostics: result.diagnostics,
        errors: result.errors,
        links: result.links,
        outline: toDocsOutline(result, kinds),
      }
    } finally {
      const elapsed = performance.now() - started

      spentMs += elapsed - (childTimes.pop() ?? 0)

      if (childTimes.length > 0) {
        childTimes[childTimes.length - 1] += elapsed
      }

      await yieldToEventLoop()
    }
  }

  /** The Markdown a page renders, for these checks: links rewritten, `:::index` scopes removed. */
  const prepare = (path: string, content: string) => {
    const { markdown, rewrites } = rewritePayloadMarkdownDocsLinksWithMap({
      doc: { sourcePath: path },
      docsSet,
      markdown: content,
    })

    return { rewrites, ...stripIndexScopes(markdown) }
  }

  // Outlines of manifest pages that have none yet (a page that is not rendered in scope, or was
  // never indexed): rendered once, on the first reference that its own page does not resolve.
  let allOutlines: Promise<void> | undefined
  const ensureAllOutlines = () =>
    (allOutlines ??= (async () => {
      for (const file of manifest.files) {
        // A page being rendered (the one asking) gets its outline from that render.
        if (outlineOf(file) || renderedPaths.has(file.path) || !budgetLeft()) {
          continue
        }

        try {
          // Entries do not depend on code highlighting: the cheaper render is enough.
          const result = await renderBody(prepare(file.path, file.content).markdown, {
            code: { ...((renderConfig as { code?: object }).code ?? {}), enhanced: false },
          })

          outlines.set(file.path, result.outline)
        } catch (error) {
          logSyncFailure(req, error, `Docs sync diagnostics could not render ${file.path} for its entries.`)
        }
      }
    })())

  let foreignSets: Promise<ForeignDocsSet[]> | undefined
  const getForeignSets = () => (foreignSets ??= findForeignDocsSets(context))
  let foreignPages: Promise<DocsReferencePage[]> | undefined
  const getForeignPages = () =>
    (foreignPages ??= getForeignSets().then((sets) => findForeignReferencePages(context, sets)))
  const ownSetId = String(source.docsSet.id)

  const ownPages = (): DocsReferencePage[] =>
    manifest.files.flatMap((file) => {
      const outline = outlineOf(file)

      return outline ? [{ docsSetId: ownSetId, outline, route: file.route, title: file.title }] : []
    })

  /** `resolve.ref` for one page: the docs set's other pages, then the other docs sets, then the host's resolver. */
  const resolveRefFor = (file: ValidatedDocsManifestFile) => async (target: string) => {
    await ensureAllOutlines()

    const own = matchDocsReference({ currentRoute: file.route, docsSetId: ownSetId, pages: ownPages(), target })
    const match =
      own ??
      matchDocsReference({ currentRoute: file.route, docsSetId: ownSetId, pages: await getForeignPages(), target })

    return toResolvedReference(match) ?? (hostResolve.ref ? hostResolve.ref(target) : undefined)
  }

  const renderPage = async (file: ValidatedDocsManifestFile): Promise<void> => {
    renderedPaths.add(file.path)
    const offset = file.bodyLineOffset ?? 0
    const { markdown, rewrites, setIndexLines } = prepare(file.path, file.content)
    const page: DocsAnchorPage = { content: file.content, path: file.path, route: file.route }

    if (!markdown.trim()) {
      // Docs pages render nothing for an empty body.
      page.rendered = { headings: [], ids: [] }
      rendered.push({ file, links: [], markdown, page, rewrites })

      return
    }

    try {
      const result = await renderBody(markdown, { resolve: { ...hostResolve, ref: resolveRefFor(file) } })

      outlines.set(file.path, result.outline)

      if (result.errors.length > 0) {
        logSyncFailure(req, new Error(result.errors.join('\n')), `payload-markdown reported a render failure for ${file.path}.`)
      }

      for (const item of result.diagnostics) {
        // A set index is checked as a page index; "nothing on this page" does not apply to it.
        if (item.code === 'index-empty' && item.line !== undefined && setIndexLines.has(item.line)) {
          continue
        }

        // A render failure carries the raw exception text (server paths): log it, send a generic one.
        const failed = item.code === 'render-failed'

        diagnostics.push({
          ...(item.code ? { code: item.code } : {}),
          ...(item.line !== undefined && item.column !== undefined ? { column: item.column } : {}),
          ...(item.line !== undefined ? { line: item.line + offset } : {}),
          message: failed ? RENDER_FAILED_MESSAGE : item.message,
          path: file.path,
          severity: toDiagnosticSeverity(item.severity),
          source: item.source || 'render',
        })
      }

      page.rendered = result.anchors
      rendered.push({ file, links: result.links, markdown, page, rewrites })
    } catch (error) {
      logSyncFailure(req, error, `Docs sync diagnostics could not render ${file.path}.`)
      diagnostics.push({
        code: 'page_not_rendered',
        message: 'payload-markdown could not render this page for the sync checks. See the server log.',
        path: file.path,
        severity: 'error',
        source: 'sync',
      })
    }
  }

  // Changed pages first, so a budget that runs out leaves unchanged pages unchecked; within each,
  // pages with references last, so the pages they name are rendered (and indexed) before them.
  const byRefs = (files: ValidatedDocsManifestFile[]) => [
    ...files.filter((file) => !hasRefs(file)),
    ...files.filter(hasRefs),
  ]
  const ordered = [
    ...byRefs(manifest.files.filter((file) => changed.has(file.path))),
    ...byRefs(manifest.files.filter((file) => !changed.has(file.path))),
  ]
  let scope = requestedScope
  let inScope = requestedScope === 'full' ? total : changed.size

  const renderInScope = async (files: ValidatedDocsManifestFile[]) => {
    for (const file of files) {
      if (renderedPaths.has(file.path)) {
        continue
      }

      if (!budgetLeft()) {
        return
      }

      await renderPage(file)
    }
  }

  await renderInScope(requestedScope === 'full' ? ordered : ordered.filter((file) => changed.has(file.path)))

  if (scope === 'changed') {
    let dropsHeadingIds = false

    try {
      const previous = new Map(syncPlan.existingDocs.map((record) => [record.sourcePath, record.content]))

      dropsHeadingIds = rendered.some(({ file, page }) => {
        const before = previous.get(file.path)
        const now = new Set((page.rendered?.headings ?? []).map(({ id }) => id))

        return before !== undefined && render.extractHeadingAnchors(before).some(({ id }) => !now.has(id))
      })
    } catch (error) {
      logSyncFailure(req, error, 'Docs sync diagnostics could not compare heading ids.')
      dropsHeadingIds = true
    }

    if (dropsHeadingIds) {
      scope = 'full'
      inScope = total
      await renderInScope(ordered)
    }
  }

  const checkedInScope = ordered.filter((file) => renderedPaths.has(file.path)).length
  const unchecked = Math.max(0, inScope - checkedInScope)

  if (unchecked > 0) {
    diagnostics.push({
      code: 'check_budget_exhausted',
      message: `The render budget (${Math.round(maxRenderMs / 1000)} s or ${maxPages} pages per request, sync.diagnostics.budget) ran out: ${unchecked} of ${inScope} pages were not checked.${strict ? ' Strict checks need every page checked.' : ''}`,
      severity: strict ? 'error' : 'info',
      source: 'sync',
    })
  }

  const severity = strict ? 'error' : 'warning'

  try {
    const targets = collectTargets(context, syncPlan)
    const renderedByPath = new Map(rendered.map((entry) => [entry.page.path, entry.page]))
    const filesByPath = new Map(manifest.files.map((file) => [file.path, file]))
    const anchorSources: DocsAnchorSource[] = [
      renderedIdsAnchorSource,
      // Entry and heading ids of a page this sync does not render, from its stored outline.
      {
        name: 'outline',
        collect: (page) => {
          const file = filesByPath.get(page.path)
          const outline = file ? outlineOf(file) : undefined

          return outline ? [...outline.entries.map(({ id }) => id), ...outline.headings.map(({ id }) => id)] : undefined
        },
      },
      createHeadingAnchorSource(render.extractHeadingAnchors),
    ]
    const index = createDocsLinkIndex({
      anchorSources,
      docsSet,
      foreignRouteBases: toForeignRouteBases(await getForeignSets()),
      pages: targets.pages.map((page) => renderedByPath.get(page.path) ?? page),
      // A page that was not rendered may have ids that are not headings: render it (within the
      // budget) before reporting a broken anchor. Its own findings are not part of this check.
      renderForAnchors: async (page): Promise<DocsRenderedAnchors | undefined> => {
        if (!budgetLeft()) {
          return undefined
        }

        try {
          const result = await renderBody(prepare(page.path, page.content).markdown)
          const file = filesByPath.get(page.path)

          // An unchanged page rendered anyway: its outline is current, so it is kept too.
          if (file && file.content === page.content && !outlines.has(page.path)) {
            outlines.set(page.path, result.outline)
          }

          return result.anchors
        } catch (error) {
          logSyncFailure(req, error, `Docs sync diagnostics could not render ${page.path} for its anchors.`)

          return undefined
        }
      },
      routes: targets.routes,
    })

    for (const entry of rendered) {
      try {
        diagnostics.push(
          ...(await checkDocsPageLinks({
            index,
            lineOffset: entry.file.bodyLineOffset ?? 0,
            links: entry.links,
            markdown: entry.markdown,
            page: entry.page,
            rewrites: entry.rewrites,
            severity,
            source: entry.file.content,
          })),
        )
      } catch (error) {
        logSyncFailure(req, error, `Docs sync link checks failed for ${entry.file.path}.`)
        diagnostics.push({
          code: 'link_check_failed',
          message: 'The links of this page could not be checked. See the server log.',
          path: entry.file.path,
          severity: 'error',
          source: 'sync',
        })
      }
    }
  } catch (error) {
    logSyncFailure(req, error, 'Docs sync link checks failed.')
    diagnostics.push({
      code: 'link_check_failed',
      message: 'Links could not be checked. See the server log.',
      severity: 'error',
      source: 'sync',
    })
  }

  return buildSyncDiagnosticsReport({
    diagnostics,
    ignored,
    pages: { checked: checkedInScope, total, unchecked },
    scope,
    status: 'checked',
    strict,
  })
}

/**
 * The diagnostics of a sync request. Never throws: anything that goes wrong is reported as a
 * `source: 'sync'` error item. `outlines` receives the outline of every manifest page rendered
 * here, by source path.
 */
export const checkSyncDiagnostics = (
  context: SyncContext,
  syncPlan: SyncPlan,
  outlines: Map<string, DocsOutline> = new Map(),
): Promise<DocsSyncDiagnosticsReport> =>
  runExclusive(async () => {
    try {
      return await checkSyncDiagnosticsNow(context, syncPlan, outlines)
    } catch (error) {
      logSyncFailure(context.req, error, 'Docs sync diagnostics failed.')

      return buildSyncDiagnosticsReport({
        diagnostics: [
          {
            code: 'diagnostics_unavailable',
            message: 'The sync checks failed unexpectedly, so the pages were not checked. See the server log.',
            severity: 'error',
            source: 'sync',
          },
        ],
        pages: { checked: 0, total: context.manifest.files.length },
        scope: 'changed',
        status: 'failed',
        strict: isStrictSync(context),
      })
    }
  })

/** The `diagnostics_failed` rejection of an applied strict sync (nothing of the docs was written). */
export const rejectStrictSync = ({
  diagnostics,
  syncRunId,
}: {
  diagnostics: DocsSyncDiagnosticsReport
  syncRunId?: number | string
}): never => {
  const failing = diagnostics.items.filter(isStrictFailure)
  const pages = new Set(failing.map((item) => item.path ?? ''))

  return rejectSync(
    'diagnostics_failed',
    `Strict checks failed: ${diagnostics.counts.error} error(s) and ${diagnostics.counts.warning} warning(s) in ${pages.size} file(s). No docs were written.`,
    422,
    {
      diagnostics,
      issues: failing.slice(0, 200).map((item) => ({
        code: item.code ?? item.source,
        message: `${item.line !== undefined ? `line ${item.line}${item.column !== undefined ? `:${item.column}` : ''}: ` : ''}${item.message}`,
        ...(item.path ? { path: item.path } : {}),
        // Under strict checks warnings are the cause of the rejection too.
        severity: 'error' as const,
      })),
      ...(syncRunId !== undefined ? { syncRunId: String(syncRunId) } : {}),
    },
  )
}
