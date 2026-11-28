/**
 * Link and anchor checks for a sync. Links are resolved exactly as docs pages serve them: the
 * page renders `rewritePayloadMarkdownDocsLinks` output, so the hrefs a reader follows are the
 * rewritten ones, and those are what is checked against the routes the docs set will have after
 * the sync. External URLs and images are never checked, and neither are routes that belong to
 * another docs set (this sync cannot know them).
 *
 * Anchor ids come from pluggable sources (`DocsAnchorSource`): every id in a rendered page, and
 * heading ids for pages that were not rendered. Before a fragment is reported for a page that was
 * not rendered, the page is rendered (when the caller allows it), so ids that are not headings
 * (raw HTML, generated tab panels, a later renderer's table rows) are found too.
 * Pure module: the renderer's helpers are passed in.
 */
import type { DocsLinkDocsSet, DocsLinkRewrite } from '../routing/docsLinks.js'
import type { DocsSyncDiagnostic, DocsSyncDiagnosticSeverity } from './diagnostics.js'

import { isExternalHref } from '../routing/docsLinks.js'
import { isRouteDescendant, joinRouteSegments, normalizeRoutePath } from '../routing/paths.js'

/** What the checker keeps of a rendered page: ids it can link to (never the HTML). */
export type DocsRenderedAnchors = {
  /** Heading anchors from the renderer. */
  headings?: Array<{ id: string }>
  /** Every `id` attribute in the rendered output (headings, raw HTML, generated ids). */
  ids?: string[]
}

/** A docs page as an anchor source sees it. `rendered` is set once the sync rendered it. */
export type DocsAnchorPage = {
  /** The Markdown body (frontmatter removed), as stored and rendered. */
  content: string
  path: string
  rendered?: DocsRenderedAnchors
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

/** Every id of a rendered page. */
export const renderedIdsAnchorSource: DocsAnchorSource = {
  name: 'rendered-ids',
  collect: (page) => page.rendered?.ids,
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

/** `id` attributes of rendered (sanitized) HTML. */
export const collectHtmlIds = (html: string): string[] =>
  [...html.matchAll(/\sid=(?:"([^"]*)"|'([^']*)')/g)].flatMap((match) => {
    const id = match[1] ?? match[2]

    return id ? [id.replace(/&amp;/g, '&').replace(/&quot;/g, '"').replace(/&#39;/g, "'")] : []
  })

/** Something a link can point at after the sync. Only docs pages carry anchors. */
export type DocsLinkTarget = { kind: 'doc'; page: DocsAnchorPage } | { kind: 'route'; route: string }

export type DocsLinkResolution =
  /** Served by this docs set. */
  | { kind: 'foreign' }
  /** Under another docs set's routes: not this sync's business. */
  | { kind: 'found'; target: DocsLinkTarget }
  /** Nothing serves it; `route` is how to name it (the docs route for product-nested aliases). */
  | { kind: 'missing'; route: string }

export type DocsLinkIndex = {
  docsSet: DocsLinkDocsSet
  /**
   * Whether `page` has the anchor `id`: true, false, or undefined when that cannot be known
   * (the page would have to be rendered and the caller's budget does not allow it).
   */
  hasAnchor: (page: DocsAnchorPage, id: string) => Promise<boolean | undefined>
  resolve: (route: string) => DocsLinkResolution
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

const isAtOrBelow = (base: string, route: string): boolean =>
  normalizeRoutePath(base) === route || isRouteDescendant(base, route)

/**
 * Routes the docs set serves after the sync: every page and asset route given, the docs set
 * root (always served, with or without `index.md`), the generated `llms.txt` / `llms-full.txt`
 * below the docs set, skill zips for synced skills and, for product-nested sets, the product
 * route and the `<productRoute>/<path>` aliases of docs routes (src/next/route.ts).
 */
export const createDocsLinkIndex = ({
  anchorSources,
  docsSet,
  foreignRouteBases = [],
  pages,
  renderForAnchors,
  routes = [],
}: {
  anchorSources: DocsAnchorSource[]
  docsSet: DocsLinkDocsSet
  /** Route bases (and product routes) of the other docs sets of the site. */
  foreignRouteBases?: string[]
  pages: DocsAnchorPage[]
  /**
   * Renders a page that was not rendered yet and returns its anchors; undefined when it may
   * not be rendered (budget). Called at most once per page.
   */
  renderForAnchors?: (page: DocsAnchorPage) => Promise<DocsRenderedAnchors | undefined>
  /** Non-page routes (assets). */
  routes?: string[]
}): DocsLinkIndex => {
  const targets = new Map<string, DocsLinkTarget>()
  const ownBases = [docsSet.routeBase, ...(docsSet.routeMode === 'product-nested' ? [docsSet.productRoute] : [])].map(
    normalizeRoutePath,
  )
  const foreign = foreignRouteBases
    .map(normalizeRoutePath)
    .filter((base) => !ownBases.includes(base))

  for (const route of [...ownBases, ...routes]) {
    const normalized = normalizeRoutePath(route)

    targets.set(normalized, { kind: 'route', route: normalized })

    // Skills are also served as one zip per agent: <base>/skills/<agent>.zip.
    const skill = /^(.*)\/skills\/([^/]+)\/.+$/.exec(normalized)

    if (skill) {
      const zip = `${skill[1]}/skills/${skill[2]}.zip`
      targets.set(zip, { kind: 'route', route: zip })
    }
  }

  for (const page of pages) {
    targets.set(normalizeRoutePath(page.route), { kind: 'doc', page })
  }

  const find = (route: string): DocsLinkTarget | undefined => {
    const direct = targets.get(route)

    if (direct) {
      return direct
    }

    // Every route below the docs set (or its product route) serves the generated llms files.
    if (/\/llms(?:-full)?\.txt$/.test(route) && ownBases.some((base) => isRouteDescendant(base, route))) {
      return { kind: 'route', route }
    }

    return undefined
  }

  const resolve = (route: string): DocsLinkResolution => {
    const normalized = normalizeRoutePath(route)
    let named = normalized
    let target = find(normalized)

    if (!target && docsSet.routeMode === 'product-nested') {
      const productRoute = normalizeRoutePath(docsSet.productRoute)

      if (isRouteDescendant(productRoute, normalized) && !isAtOrBelow(docsSet.routeBase, normalized)) {
        named = joinRouteSegments(docsSet.routeBase, normalizeAliasSuffix(normalized.slice(productRoute.length + 1)))
        target = find(named)
      }
    }

    if (target) {
      return { kind: 'found', target }
    }

    // The longest base wins: a docs set nested below this one owns its routes.
    const ownMatch = Math.max(-1, ...ownBases.filter((base) => isAtOrBelow(base, normalized)).map((base) => base.length))
    const foreignMatch = Math.max(-1, ...foreign.filter((base) => isAtOrBelow(base, normalized)).map((base) => base.length))

    return foreignMatch > ownMatch ? { kind: 'foreign' } : { kind: 'missing', route: named }
  }

  const quick = new Map<string, Promise<ReadonlySet<string>>>()
  const deep = new Map<string, Promise<ReadonlySet<string> | undefined>>()

  const collect = async (page: DocsAnchorPage): Promise<ReadonlySet<string>> => {
    const ids = new Set<string>()

    for (const source of anchorSources) {
      for (const id of (await source.collect(page)) ?? []) {
        ids.add(id)
      }
    }

    return ids
  }

  const hasAnchor = async (page: DocsAnchorPage, id: string): Promise<boolean | undefined> => {
    const key = normalizeRoutePath(page.route)

    if (!page.rendered) {
      let known = quick.get(key)

      if (!known) {
        known = collect(page)
        quick.set(key, known)
      }

      if ((await known).has(id)) {
        return true
      }

      if (!renderForAnchors) {
        return false
      }

      let rendered = deep.get(key)

      if (!rendered) {
        rendered = renderForAnchors(page).then((anchors) =>
          anchors ? collect({ ...page, rendered: anchors }) : undefined,
        )
        deep.set(key, rendered)
      }

      const ids = await rendered

      return ids ? ids.has(id) : undefined
    }

    let known = quick.get(key)

    if (!known) {
      known = collect(page)
      quick.set(key, known)
    }

    return (await known).has(id)
  }

  return { docsSet, hasAnchor, resolve }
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

/**
 * A path the rewriter left relative resolves like a browser would, against the page route.
 * Undefined when a browser could not resolve it either.
 */
const resolveAgainstPage = (path: string, pageRoute: string): string | undefined => {
  try {
    const url = new URL(path, `https://docs.invalid${normalizeRoutePath(pageRoute)}`)

    // `\\host/x` and `//host/x` leave the site.
    return url.host === 'docs.invalid' ? url.pathname : undefined
  } catch {
    return undefined
  }
}

/** A renderer link (`payload-markdown/render` `links`). */
export type DocsRenderedLink = {
  kind: string
  url: string
}

/**
 * Checks the links of one rendered page. `markdown` is the rewritten Markdown the page renders,
 * `rewrites` what the rewriter changed (to name the link as written), `links` the renderer's
 * links for `markdown`. Identical findings (a broken reference definition used twice) are
 * reported once.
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
  const seen = new Set<string>()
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

  const report = (url: string, code: 'broken_anchor' | 'broken_link', message: (authored: string) => string) => {
    const place = locate(url)
    const diagnostic: DocsSyncDiagnostic = {
      code,
      ...(place.line !== undefined && place.column !== undefined ? { column: place.column } : {}),
      ...(place.line !== undefined ? { line: place.line + 1 + lineOffset } : {}),
      message: message(place.authored),
      path: page.path,
      severity,
      source: 'link',
    }
    const key = `${code}\u0000${diagnostic.message}\u0000${place.authored}`

    if (!seen.has(key)) {
      seen.add(key)
      diagnostics.push(diagnostic)
    }
  }

  for (const link of links) {
    const url = link.url.trim()

    if (link.kind === 'image' || !url || isExternalHref(url) || /^[\\/]{2}/.test(url)) {
      continue
    }

    const { fragment, path } = splitHref(url)
    const anchor = fragment === undefined ? '' : decode(fragment)

    if (path === '' && anchor === '') {
      continue
    }

    const resolvedPath = path ? (path.startsWith('/') ? path : resolveAgainstPage(path, page.route)) : page.route

    if (resolvedPath === undefined) {
      report(url, 'broken_link', (authored) => `Link "${authored}" cannot be resolved to a URL of this site.`)
      continue
    }

    const route = normalizeRoutePath(decode(resolvedPath))
    const resolution: DocsLinkResolution = path ? index.resolve(route) : { kind: 'found', target: { kind: 'doc', page } }

    if (resolution.kind === 'foreign') {
      locate(url)
      continue
    }

    if (resolution.kind === 'missing') {
      report(
        url,
        'broken_link',
        (authored) =>
          `Link "${authored}" goes to ${resolution.route}, which no page or file of this docs set serves after this sync.`,
      )
      continue
    }

    const { target } = resolution

    if (anchor === '' || target.kind !== 'doc' || (await index.hasAnchor(target.page, anchor)) !== false) {
      locate(url)
      continue
    }

    report(url, 'broken_anchor', (authored) =>
      target.page === page || normalizeRoutePath(target.page.route) === normalizeRoutePath(page.route)
        ? `Link "${authored}" goes to #${anchor}, but this page has no element with that id.`
        : `Link "${authored}" goes to #${anchor} on ${normalizeRoutePath(target.page.route)}, but that page has no element with that id.`,
    )
  }

  return diagnostics
}
