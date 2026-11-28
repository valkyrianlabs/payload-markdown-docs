/**
 * Link and anchor checks for a sync. Links are resolved exactly as docs pages serve them: the
 * page renders `rewritePayloadMarkdownDocsLinks` output, so the hrefs a reader follows are the
 * rewritten ones, and those are what is checked against the routes the docs set will have after
 * the sync. External URLs and images are never checked.
 *
 * Anchor ids come from pluggable sources (`DocsAnchorSource`), so ids from elsewhere (a later
 * payload-markdown also returns ids for table rows) can be added without touching the checker.
 * Pure module: the renderer's heading extractor is passed in.
 */
import type { DocsLinkDocsSet, DocsLinkRewrite } from '../routing/docsLinks.js'
import type { DocsSyncDiagnostic, DocsSyncDiagnosticSeverity } from './diagnostics.js'

import { isExternalHref } from '../routing/docsLinks.js'
import { isRouteDescendant, joinRouteSegments, normalizeRoutePath } from '../routing/paths.js'

/** A docs page as an anchor source sees it. `rendered` is set when the sync rendered it. */
export type DocsAnchorPage = {
  /** The Markdown body (frontmatter removed), as stored and rendered. */
  content: string
  path: string
  /** The renderer's result for this page (headings, and whatever later versions add). */
  rendered?: {
    headings?: Array<{ id: string }>
  } & Record<string, unknown>
  route: string
}

/**
 * Ids a page provides as `#fragment` targets. Return undefined when this source has nothing to
 * say about the page.
 */
export type DocsAnchorSource = {
  collect: (page: DocsAnchorPage) => Iterable<string> | Promise<Iterable<string> | undefined> | undefined
  /** Stable name, for logs and tests. */
  name: string
}

/**
 * Heading ids: the renderer's own `headings` when the page was rendered, otherwise the
 * renderer's `extractHeadingAnchors` (pure and synchronous, no HTML).
 */
export const createHeadingAnchorSource = (
  extractHeadingAnchors: (markdown: string) => Array<{ id: string }>,
): DocsAnchorSource => ({
  name: 'headings',
  collect: (page) => (page.rendered?.headings ?? extractHeadingAnchors(page.content)).map(({ id }) => id),
})

/** Something a link can point at after the sync. Only docs pages carry anchors. */
export type DocsLinkTarget =
  | { kind: 'doc'; page: DocsAnchorPage }
  | { kind: 'route'; route: string }

export type DocsLinkIndex = {
  /** Anchor ids of a docs page (memoized per route). */
  anchorsOf: (page: DocsAnchorPage) => Promise<ReadonlySet<string>>
  docsSet: DocsLinkDocsSet
  /** The target serving `route`, after product-nested alias resolution. */
  resolve: (route: string) => DocsLinkTarget | undefined
}

const normalizeAliasSuffix = (suffix: string): string => {
  const segments = suffix
    .split('/')
    .map((segment) => segment.trim().replace(/\.md$/i, ''))
    .filter(Boolean)

  if (segments.at(-1)?.toLowerCase() === 'index') {
    segments.pop()
  }

  return segments.join('/')
}

/**
 * Routes the docs set serves after the sync: every page and asset route given, the docs set
 * root (always served, with or without `index.md`) and, for product-nested sets, the product
 * route and the `<productRoute>/<path>` aliases of docs routes (src/next/route.ts).
 */
export const createDocsLinkIndex = ({
  anchorSources,
  docsSet,
  pages,
  routes = [],
}: {
  anchorSources: DocsAnchorSource[]
  docsSet: DocsLinkDocsSet
  pages: DocsAnchorPage[]
  /** Non-page routes (assets). */
  routes?: string[]
}): DocsLinkIndex => {
  const targets = new Map<string, DocsLinkTarget>()

  for (const route of [docsSet.routeBase, ...routes]) {
    targets.set(normalizeRoutePath(route), { kind: 'route', route: normalizeRoutePath(route) })
  }

  if (docsSet.routeMode === 'product-nested') {
    const productRoute = normalizeRoutePath(docsSet.productRoute)

    if (!targets.has(productRoute)) {
      targets.set(productRoute, { kind: 'route', route: productRoute })
    }
  }

  for (const page of pages) {
    targets.set(normalizeRoutePath(page.route), { kind: 'doc', page })
  }

  const anchors = new Map<string, Promise<ReadonlySet<string>>>()

  const resolve = (route: string): DocsLinkTarget | undefined => {
    const normalized = normalizeRoutePath(route)
    const direct = targets.get(normalized)

    if (direct || docsSet.routeMode !== 'product-nested') {
      return direct
    }

    const productRoute = normalizeRoutePath(docsSet.productRoute)

    if (!isRouteDescendant(productRoute, normalized) || isRouteDescendant(docsSet.routeBase, normalized)) {
      return undefined
    }

    return targets.get(
      joinRouteSegments(docsSet.routeBase, normalizeAliasSuffix(normalized.slice(productRoute.length + 1))),
    )
  }

  const anchorsOf = (page: DocsAnchorPage): Promise<ReadonlySet<string>> => {
    const key = normalizeRoutePath(page.route)
    let pending = anchors.get(key)

    if (!pending) {
      pending = (async () => {
        const ids = new Set<string>()

        for (const source of anchorSources) {
          for (const id of (await source.collect(page)) ?? []) {
            ids.add(id)
          }
        }

        return ids
      })()
      anchors.set(key, pending)
    }

    return pending
  }

  return { anchorsOf, docsSet, resolve }
}

const decode = (value: string): string => {
  try {
    return decodeURIComponent(value)
  } catch {
    return value
  }
}

const splitHref = (href: string): { fragment?: string; path: string } => {
  const hashIndex = href.indexOf('#')
  const beforeHash = hashIndex >= 0 ? href.slice(0, hashIndex) : href
  const queryIndex = beforeHash.indexOf('?')

  return {
    ...(hashIndex >= 0 ? { fragment: href.slice(hashIndex + 1) } : {}),
    path: queryIndex >= 0 ? beforeHash.slice(0, queryIndex) : beforeHash,
  }
}

/** A path the rewriter left relative resolves like a browser would, against the page route. */
const resolveAgainstPage = (path: string, pageRoute: string): string =>
  new URL(path, `https://docs.invalid${normalizeRoutePath(pageRoute)}`).pathname

/** A renderer link (`payload-markdown/render` `links`). */
export type DocsRenderedLink = {
  kind: string
  url: string
}

/**
 * Checks the links of one rendered page. `markdown` is the rewritten Markdown the page renders,
 * `rewrites` what the rewriter changed (to name the link as written), `links` the renderer's
 * links for `markdown`.
 */
export const checkDocsPageLinks = async ({
  index,
  lineOffset = 0,
  links,
  markdown,
  page,
  rewrites,
  severity,
  source,
}: {
  index: DocsLinkIndex
  lineOffset?: number
  links: DocsRenderedLink[]
  markdown: string
  page: DocsAnchorPage
  rewrites: DocsLinkRewrite[]
  severity: DocsSyncDiagnosticSeverity
  /** The page's body before rewriting (for columns of links as written). */
  source: string
}): Promise<DocsSyncDiagnostic[]> => {
  const diagnostics: DocsSyncDiagnostic[] = []
  const unused = rewrites.map((rewrite) => ({ ...rewrite, used: false }))
  const markdownLines = markdown.split('\n')
  const sourceLines = source.split('\n')
  let searchLine = 0

  const locate = (url: string): { authored: string; column?: number; line?: number } => {
    const rewrite = unused.find((candidate) => !candidate.used && candidate.rewritten.trim() === url)

    if (rewrite) {
      rewrite.used = true
      searchLine = rewrite.line
      const column = sourceLines[rewrite.line]?.indexOf(rewrite.href)

      return {
        authored: rewrite.href.trim(),
        ...(column !== undefined && column >= 0 ? { column: column + 1 } : {}),
        line: rewrite.line,
      }
    }

    for (let line = searchLine; line < markdownLines.length; line++) {
      const column = markdownLines[line].indexOf(url)

      if (column >= 0) {
        searchLine = line

        return {
          authored: url,
          ...(markdownLines[line] === sourceLines[line] ? { column: column + 1 } : {}),
          line,
        }
      }
    }

    return { authored: url }
  }

  for (const link of links) {
    const url = link.url.trim()

    if (link.kind === 'image' || !url || isExternalHref(url)) {
      continue
    }

    const { fragment, path } = splitHref(url)
    const route = path
      ? normalizeRoutePath(decode(path.startsWith('/') ? path : resolveAgainstPage(path, page.route)))
      : normalizeRoutePath(page.route)
    const anchor = fragment === undefined ? '' : decode(fragment)

    if (path === '' && anchor === '') {
      continue
    }

    const target = path ? index.resolve(route) : ({ kind: 'doc', page } as const)
    const report = (code: 'broken_anchor' | 'broken_link', message: (authored: string) => string) => {
      const place = locate(url)

      diagnostics.push({
        code,
        ...(place.line !== undefined && place.column !== undefined ? { column: place.column } : {}),
        ...(place.line !== undefined ? { line: place.line + 1 + lineOffset } : {}),
        message: message(place.authored),
        path: page.path,
        severity,
        source: 'link',
      })
    }

    if (!target) {
      report(
        'broken_link',
        (authored) =>
          `Link "${authored}" goes to ${route}, which no page or file of this docs set serves after this sync.`,
      )
      continue
    }

    if (anchor === '' || target.kind !== 'doc') {
      locate(url)
      continue
    }

    if ((await index.anchorsOf(target.page)).has(anchor)) {
      locate(url)
      continue
    }

    report('broken_anchor', (authored) =>
      target.page === page || normalizeRoutePath(target.page.route) === normalizeRoutePath(page.route)
        ? `Link "${authored}" goes to #${anchor}, but this page has no heading with that id.`
        : `Link "${authored}" goes to #${anchor} on ${normalizeRoutePath(target.page.route)}, but that page has no heading with that id.`,
    )
  }

  return diagnostics
}
