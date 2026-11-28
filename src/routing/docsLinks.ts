/**
 * Markdown link resolution for generated docs, shared by the HTML page renderer and the
 * llms-full.txt generator so both resolve relative and docs-root links the same way
 * (X-6). Pure string functions: no React, no Payload.
 */
import { isRouteDescendant, joinRouteSegments, normalizeRoutePath } from './paths.js'

export type DocsLinkSourceDoc = {
  sourcePath: string
}

export type DocsLinkDocsSet = {
  productRoute: string
  routeBase: string
  routeMode: 'docs-root' | 'product-nested'
}

/** Options of `rewritePayloadMarkdownDocsLinks`. */
export type RewritePayloadMarkdownDocsLinksOptions = {
  /** The page being rendered; relative links resolve from its source directory. */
  doc?: DocsLinkSourceDoc
  docsSet: DocsLinkDocsSet
  markdown: string
}

/** One link destination the rewriter saw: as written, as rewritten, and its 0-based line. */
export type DocsLinkRewrite = {
  href: string
  line: number
  rewritten: string
}

type RecordRewrite = (href: string, rewritten: string) => void

export const isExternalHref = (href: string): boolean =>
  /^[a-z][a-z0-9+.-]*:/i.test(href) || href.startsWith('//')

const splitHrefPath = (href: string): { path: string; suffix: string } => {
  const queryIndex = href.indexOf('?')
  const hashIndex = href.indexOf('#')
  const suffixIndex = [queryIndex, hashIndex]
    .filter((index) => index >= 0)
    .sort((first, second) => first - second)[0]

  if (suffixIndex === undefined) {
    return {
      path: href,
      suffix: '',
    }
  }

  return {
    path: href.slice(0, suffixIndex),
    suffix: href.slice(suffixIndex),
  }
}

const getDocDirectorySegments = (doc?: DocsLinkSourceDoc): string[] => {
  if (!doc) {
    return []
  }

  const segments = doc.sourcePath.replace(/\\/g, '/').split('/').filter(Boolean)

  segments.pop()

  return segments
}

const normalizeDocsLinkSegments = (segments: string[]): string[] => {
  const normalizedSegments: string[] = []

  for (const segment of segments) {
    const trimmedSegment = segment.trim()

    if (!trimmedSegment || trimmedSegment === '.') {
      continue
    }

    if (trimmedSegment === '..') {
      normalizedSegments.pop()
      continue
    }

    normalizedSegments.push(trimmedSegment.replace(/\.md$/i, ''))
  }

  if (normalizedSegments.at(-1)?.toLowerCase() === 'index') {
    normalizedSegments.pop()
  }

  return normalizedSegments
}

const getRouteSuffix = ({
  baseRoute,
  route,
}: {
  baseRoute: string
  route: string
}): string | undefined => {
  if (route === baseRoute) {
    return ''
  }

  if (!isRouteDescendant(baseRoute, route)) {
    return undefined
  }

  return route.slice(baseRoute.length + 1)
}

export const rewriteDocsHref = ({
  doc,
  docsSet,
  href,
}: {
  doc?: DocsLinkSourceDoc
  docsSet: DocsLinkDocsSet
  href: string
}): string => {
  const trimmedHref = href.trim()

  if (!trimmedHref || trimmedHref.startsWith('#') || isExternalHref(trimmedHref)) {
    return href
  }

  const { path, suffix } = splitHrefPath(trimmedHref)

  if (!path || path === '.') {
    return href
  }

  if (path.startsWith('/')) {
    const route = normalizeRoutePath(path)
    const routeBaseSuffix = getRouteSuffix({
      baseRoute: docsSet.routeBase,
      route,
    })

    if (routeBaseSuffix !== undefined) {
      const segments = normalizeDocsLinkSegments(routeBaseSuffix ? routeBaseSuffix.split('/') : [])

      return `${joinRouteSegments(docsSet.routeBase, ...segments)}${suffix}`
    }

    if (docsSet.routeMode === 'product-nested') {
      const productRouteSuffix = getRouteSuffix({
        baseRoute: docsSet.productRoute,
        route,
      })

      if (productRouteSuffix !== undefined) {
        if (!productRouteSuffix) {
          return href
        }

        const segments = normalizeDocsLinkSegments(productRouteSuffix.split('/'))

        return `${joinRouteSegments(
          segments.length === 0 ? docsSet.routeBase : docsSet.productRoute,
          ...segments,
        )}${suffix}`
      }
    }
  }

  const pathSegments = path.startsWith('/')
    ? path.replace(/^\/+/g, '').split('/')
    : [...getDocDirectorySegments(doc), ...path.split('/')]
  const normalizedSegments = normalizeDocsLinkSegments(pathSegments)
  const baseRoute =
    docsSet.routeMode === 'product-nested' && normalizedSegments.length > 0
      ? docsSet.productRoute
      : docsSet.routeBase

  return `${joinRouteSegments(baseRoute, ...normalizedSegments)}${suffix}`
}

const rewriteMarkdownLinkDestination = ({
  destination,
  doc,
  docsSet,
  record,
}: {
  destination: string
  doc?: DocsLinkSourceDoc
  docsSet: DocsLinkDocsSet
  record?: RecordRewrite
}): string => {
  const isAngleWrapped = destination.startsWith('<') && destination.endsWith('>')
  const href = isAngleWrapped ? destination.slice(1, -1) : destination
  const rewrittenHref = rewriteDocsHref({
    doc,
    docsSet,
    href,
  })

  record?.(href, rewrittenHref)

  return isAngleWrapped ? `<${rewrittenHref}>` : rewrittenHref
}

const rewriteMarkdownTextLinks = ({
  doc,
  docsSet,
  line,
  record,
}: {
  doc?: DocsLinkSourceDoc
  docsSet: DocsLinkDocsSet
  line: string
  record?: RecordRewrite
}): string =>
  line
    .replace(
      /(!?)\[((?:[^[\]\n]|!\[[^\]\n]*\]\((?:[^()\s]|\([^()\s]*\))+\))+)\]\(((?:[^()\s]|\([^()\s]*\))+)([ \t]+(?:"[^"\n]*"|'[^'\n]*'|\([^)\n]*\)))?\)/g,
      (match, imagePrefix, label, href, rest) => {
        if (imagePrefix) {
          return match
        }

        return `[${label}](${rewriteMarkdownLinkDestination({
          destination: href,
          doc,
          docsSet,
          record,
        })}${rest ?? ''})`
      },
    )
    .replace(
      /^([ \t]{0,3}\[[^\]\n]+\]:[ \t]*)(\S+)([ \t].*)?$/,
      (match, prefix, href, rest) => {
        if (!prefix) {
          return match
        }

        return `${prefix}${rewriteMarkdownLinkDestination({
          destination: href,
          doc,
          docsSet,
          record,
        })}${rest ?? ''}`
      },
    )
    .replace(/\bhref=(["'])(.*?)\1/g, (_match, quote, href) => {
      const rewrittenHref = rewriteDocsHref({
        doc,
        docsSet,
        href,
      })

      record?.(href, rewrittenHref)

      return `href=${quote}${rewrittenHref}${quote}`
    })

/**
 * Rewrites links in one line of Markdown outside code spans: text inside backtick code spans
 * (a run of N backticks closed by the next run of exactly N) is displayed code and stays as is.
 */
const rewriteMarkdownLineLinks = ({
  doc,
  docsSet,
  line,
  record,
}: {
  doc?: DocsLinkSourceDoc
  docsSet: DocsLinkDocsSet
  line: string
  record?: RecordRewrite
}): string => {
  if (!line.includes('`')) {
    return rewriteMarkdownTextLinks({ doc, docsSet, line, record })
  }

  let output = ''
  let textStart = 0
  let index = 0

  while (index < line.length) {
    if (line[index] !== '`') {
      index++
      continue
    }

    let runEnd = index
    while (line[runEnd] === '`') {runEnd++}
    const run = line.slice(index, runEnd)
    let close = runEnd
    let closeIndex = -1

    while (close < line.length) {
      const next = line.indexOf(run, close)
      if (next === -1) {break}
      let nextEnd = next + run.length
      if (line[nextEnd] !== '`' && (next === 0 || line[next - 1] !== '`')) {
        closeIndex = next
        break
      }
      while (line[nextEnd] === '`') {nextEnd++}
      close = nextEnd
    }

    if (closeIndex === -1) {
      index = runEnd
      continue
    }

    output += rewriteMarkdownTextLinks({ doc, docsSet, line: line.slice(textStart, index), record })
    output += line.slice(index, closeIndex + run.length)
    index = closeIndex + run.length
    textStart = index
  }

  return output + rewriteMarkdownTextLinks({ doc, docsSet, line: line.slice(textStart), record })
}

const rewriteLinks = (
  { doc, docsSet, markdown }: RewritePayloadMarkdownDocsLinksOptions,
  onRewrite?: (rewrite: DocsLinkRewrite) => void,
): string => {
  // CommonMark fences: an opening run of 3+ backticks or tildes; the block closes only on a run of
  // the same character that is at least as long, with nothing but whitespace after it.
  let fence: { char: string; length: number } | undefined

  return markdown
    .split('\n')
    .map((line, lineIndex) => {
      const fenceMatch = /^ {0,3}(`{3,}|~{3,})/.exec(line)
      const fenceInfo = fenceMatch ? line.slice(fenceMatch[0].length) : ''

      if (fence) {
        if (
          fenceMatch &&
          fenceMatch[1][0] === fence.char &&
          fenceMatch[1].length >= fence.length &&
          fenceInfo.trim() === ''
        ) {
          fence = undefined
        }

        return line
      }

      if (fenceMatch && !(fenceMatch[1][0] === '`' && fenceInfo.includes('`'))) {
        fence = { char: fenceMatch[1][0], length: fenceMatch[1].length }

        return line
      }

      return rewriteMarkdownLineLinks({
        doc,
        docsSet,
        line,
        record: onRewrite
          ? (href, rewritten) => onRewrite({ href, line: lineIndex, rewritten })
          : undefined,
      })
    })
    .join('\n')
}

/**
 * Rewrites relative and docs-root Markdown links to their docs routes, the way docs pages render
 * them: `./guide/install.md#step` from `index.md` becomes `<routeBase>/guide/install#step`.
 * Fenced code and code spans are left alone; external URLs and images are never changed.
 */
export const rewritePayloadMarkdownDocsLinks = (options: RewritePayloadMarkdownDocsLinksOptions): string =>
  rewriteLinks(options)

/**
 * Like `rewritePayloadMarkdownDocsLinks`, and also lists every destination it rewrote (sync link
 * checks use it to name the link as written and its line).
 */
export const rewritePayloadMarkdownDocsLinksWithMap = (
  options: RewritePayloadMarkdownDocsLinksOptions,
): { markdown: string; rewrites: DocsLinkRewrite[] } => {
  const rewrites: DocsLinkRewrite[] = []
  const markdown = rewriteLinks(options, (rewrite) => rewrites.push(rewrite))

  return { markdown, rewrites }
}
