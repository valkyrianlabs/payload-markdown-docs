/**
 * Diagnostics stage: renders the pages a sync touches with payload-markdown's headless renderer
 * (the same settings the docs pages use: the plugin defaults for the docs collection plus
 * `sync.diagnostics.renderer`), collects what the renderer reports, and checks links and
 * anchors against the routes the docs set will have after the sync.
 *
 * Scope: a `changed` check renders the pages this sync creates or changes. It becomes a `full`
 * check (every page) when the client asks (`checks.full`), when strict checks apply (a strict
 * verdict needs every page), and when the sync can break links in pages it does not change:
 * a route disappears or moves, or a changed page loses a heading id.
 *
 * A failure of the check itself is a diagnostic (`source: 'sync'`), never a silent skip.
 */
import type { DocsLinkDocsSet } from '../../routing/docsLinks.js'
import type {
  DocsSyncDiagnostic,
  DocsSyncDiagnosticsReport,
  DocsSyncDiagnosticsScope,
} from '../../sync/diagnostics.js'
import type { DocsAnchorPage, DocsAnchorSource } from '../../sync/linkCheck.js'
import type { ValidatedDocsManifestFile } from '../../sync/manifest.js'
import type { SyncContext } from './context.js'
import type { SyncPlan } from './plan.js'
import type { PayloadMarkdownRenderModule } from './renderer.js'

import { toMarkdownRendererOptions } from '../../rendererOptions.js'
import { rewritePayloadMarkdownDocsLinksWithMap } from '../../routing/docsLinks.js'
import {
  buildSyncDiagnosticsReport,
  isStrictFailure,
  toDiagnosticSeverity,
} from '../../sync/diagnostics.js'
import {
  checkDocsPageLinks,
  createDocsLinkIndex,
  createHeadingAnchorSource,
} from '../../sync/linkCheck.js'
import { loadPayloadMarkdownRender } from './renderer.js'
import { logSyncFailure, rejectSync } from './respond.js'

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

/** A route this sync removes or moves, so unchanged pages may now link to nothing. */
const removesOrMovesRoutes = ({ plan }: SyncPlan): boolean =>
  plan.archive.length > 0 ||
  plan.delete.length > 0 ||
  plan.draft.length > 0 ||
  plan.update.some((change) => change.current && change.desired && change.current.route !== change.desired.route)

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

/** A changed page no longer has a heading id it had, so links to it from other pages may break. */
const dropsHeadingIds = (
  { existingDocs }: SyncPlan,
  rendered: RenderedPage[],
  render: PayloadMarkdownRenderModule,
): boolean => {
  const previous = new Map(existingDocs.map((record) => [record.sourcePath, record.content]))

  return rendered.some(({ file, page }) => {
    const before = previous.get(file.path)

    if (before === undefined) {
      return false
    }

    const now = new Set((page.rendered?.headings ?? []).map(({ id }) => id))

    return render.extractHeadingAnchors(before).some(({ id }) => !now.has(id))
  })
}

export const checkSyncDiagnostics = async (
  context: SyncContext,
  syncPlan: SyncPlan,
): Promise<DocsSyncDiagnosticsReport> => {
  const { manifest, options, req } = context
  const strict = isStrictSync(context)
  const total = manifest.files.length
  const requestedScope: DocsSyncDiagnosticsScope =
    strict || manifest.checks.full || removesOrMovesRoutes(syncPlan) ? 'full' : 'changed'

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
      pages: { checked: 0, total },
      scope: requestedScope,
      status: 'disabled',
      strict,
    })
  }

  let render: PayloadMarkdownRenderModule

  try {
    render = await loadPayloadMarkdownRender()
  } catch (error) {
    logSyncFailure(req, error, 'Docs sync diagnostics could not load payload-markdown/render.')

    return buildSyncDiagnosticsReport({
      diagnostics: [
        {
          code: 'diagnostics_unavailable',
          message:
            'payload-markdown/render could not be loaded (payload-markdown 1.8.1 or later is required), so no page was checked. See the server log.',
          severity: 'error',
          source: 'sync',
        },
      ],
      pages: { checked: 0, total },
      scope: requestedScope,
      status: 'failed',
      strict,
    })
  }

  const docsSet = toDocsLinkDocsSet(context)
  const renderConfig = {
    collectionSlug: options.docsCollectionSlug,
    scope: 'field' as const,
    // The Payload instance: payload-markdown reads its plugin settings (and appearance palettes)
    // from it, exactly as the docs page renderer does for this collection.
    settings: req.payload,
    ...toMarkdownRendererOptions(options.diagnostics?.renderer),
  }
  const diagnostics: DocsSyncDiagnostic[] = []
  const rendered: RenderedPage[] = []
  const renderedPaths = new Set<string>()

  const renderPage = async (file: ValidatedDocsManifestFile): Promise<void> => {
    renderedPaths.add(file.path)
    const offset = file.bodyLineOffset ?? 0
    const { markdown, rewrites } = rewritePayloadMarkdownDocsLinksWithMap({
      doc: { sourcePath: file.path },
      docsSet,
      markdown: file.content,
    })
    const page: DocsAnchorPage = { content: file.content, path: file.path, route: file.route }

    if (!markdown.trim()) {
      // Docs pages render nothing for an empty body.
      page.rendered = { headings: [] }
      rendered.push({ file, links: [], markdown, page, rewrites })

      return
    }

    try {
      const result = await render.renderMarkdown(markdown, renderConfig)

      for (const item of result.diagnostics) {
        diagnostics.push({
          ...(item.code ? { code: item.code } : {}),
          ...(item.line !== undefined && item.column !== undefined ? { column: item.column } : {}),
          ...(item.line !== undefined ? { line: item.line + offset } : {}),
          message: item.message,
          path: file.path,
          severity: toDiagnosticSeverity(item.severity),
          source: item.source || 'render',
        })
      }

      page.rendered = { ...result, headings: result.headings }
      rendered.push({ file, links: result.links, markdown, page, rewrites })
    } catch (error) {
      logSyncFailure(req, error, `Docs sync diagnostics could not render ${file.path}.`)
      diagnostics.push({
        code: 'diagnostics_failed',
        message: 'payload-markdown could not render this page for the sync checks. See the server log.',
        path: file.path,
        severity: 'error',
        source: 'sync',
      })
    }
  }

  const changed = requestedScope === 'full' ? undefined : changedPaths(syncPlan)

  for (const file of manifest.files) {
    if (!changed || changed.has(file.path)) {
      await renderPage(file)
    }
  }

  let scope = requestedScope

  if (scope === 'changed' && dropsHeadingIds(syncPlan, rendered, render)) {
    scope = 'full'

    for (const file of manifest.files) {
      if (!renderedPaths.has(file.path)) {
        await renderPage(file)
      }
    }
  }

  const targets = collectTargets(context, syncPlan)
  const renderedByPath = new Map(rendered.map((entry) => [entry.page.path, entry.page]))
  const anchorSources: DocsAnchorSource[] = [createHeadingAnchorSource(render.extractHeadingAnchors)]
  const index = createDocsLinkIndex({
    anchorSources,
    docsSet,
    pages: targets.pages.map((page) => renderedByPath.get(page.path) ?? page),
    routes: targets.routes,
  })

  for (const entry of rendered) {
    diagnostics.push(
      ...(await checkDocsPageLinks({
        index,
        lineOffset: entry.file.bodyLineOffset ?? 0,
        links: entry.links,
        markdown: entry.markdown,
        page: entry.page,
        rewrites: entry.rewrites,
        severity: strict ? 'error' : 'warning',
        source: entry.file.content,
      })),
    )
  }

  return buildSyncDiagnosticsReport({
    diagnostics,
    pages: { checked: renderedPaths.size, total },
    scope,
    status: 'checked',
    strict,
  })
}

/**
 * Strict checks reject an applied sync before anything is written. Dry runs are answered as
 * usual; their `diagnostics.passed` is false and `pmdocs plan --strict` exits non-zero.
 */
export const assertDiagnosticsPolicy = ({
  diagnostics,
  policy,
}: {
  diagnostics: DocsSyncDiagnosticsReport
  policy: SyncContext['policy']
}): void => {
  if (!policy.apply || diagnostics.passed) {
    return
  }

  const failing = diagnostics.items.filter(isStrictFailure)
  const pages = new Set(failing.map((item) => item.path ?? ''))

  rejectSync(
    'diagnostics_failed',
    `Strict checks failed: ${diagnostics.counts.error} error(s) and ${diagnostics.counts.warning} warning(s) in ${pages.size} file(s). Nothing was written.`,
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
    },
  )
}
