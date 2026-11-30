/**
 * `:ref` resolution across pages. payload-markdown resolves a reference against the entries and
 * headings of its own page and asks the host (`resolve.ref`) for the rest; this is pmdocs' answer,
 * with payload-markdown's published matching rules (directive spec `inline.ref`) applied to the
 * stored outlines of other pages.
 *
 * Search order: the pages of the reference's own docs set, then the other docs sets of the site.
 * Within a scope the best score wins (the same scores as on the page); equal scores go to the
 * first page in navigation order. A target that starts with `#` names an id of the page itself,
 * so it is never resolved here. Pure module.
 */
import type { DocsOutline, DocsOutlineEntry } from './outline.js'

/** A page whose outline references can resolve against. */
export type DocsReferencePage = {
  /** Docs set id; pages without one count as the reference's own set when it has none either. */
  docsSetId?: string
  outline: DocsOutline
  route: string
  title?: string
}

export type DocsReferenceMatch = {
  entry: DocsOutlineEntry
  /** `route#id`. */
  href: string
  page: DocsReferencePage
  score: number
}

const stripPositionals = (text: string): string => text.replace(/<[^<>]*>/g, ' ').replace(/\s+/g, ' ').trim()

const tokens = (value: string): string[] => stripPositionals(value).split(' ').filter(Boolean)

/**
 * How well `target` names `entry` (payload-markdown `scoreRefEntry`): lower is better, undefined
 * is no match. -1 the explicit fact id, 0 the key, otherwise the number of caption and path tokens
 * before the target's tokens, which must end the sequence and cover the entry's own name.
 */
export const scoreReferenceEntry = (target: string, entry: DocsOutlineEntry): number | undefined => {
  if (entry.fact && entry.fact === target) {
    return -1
  }

  const wanted = tokens(target)

  if (wanted.length === 0) {
    return undefined
  }

  if (entry.key && stripPositionals(entry.key) === wanted.join(' ')) {
    return 0
  }

  const own = tokens(entry.path[entry.path.length - 1] ?? entry.name)
  const sequence = [...tokens(entry.table?.caption ?? ''), ...tokens(entry.path.join(' '))]

  if (own.length === 0 || wanted.length < own.length || wanted.length > sequence.length) {
    return undefined
  }

  const offset = sequence.length - wanted.length

  return wanted.every((token, index) => sequence[offset + index] === token) ? offset : undefined
}

/** The best match among `pages` (in priority order), or undefined. */
const bestMatch = (target: string, pages: readonly DocsReferencePage[]): DocsReferenceMatch | undefined => {
  let best: DocsReferenceMatch | undefined

  for (const page of pages) {
    for (const entry of page.outline.entries) {
      const score = scoreReferenceEntry(target, entry)

      if (score !== undefined && (best === undefined || score < best.score)) {
        best = { entry, href: `${page.route}#${entry.id}`, page, score }
      }
    }
  }

  return best
}

/**
 * Resolves a `:ref` target that its own page did not. `pages` are in navigation order; the
 * current page is skipped. Own docs set first, then the rest.
 */
export const matchDocsReference = ({
  currentRoute,
  docsSetId,
  pages,
  target,
}: {
  currentRoute?: string
  docsSetId?: string
  pages: readonly DocsReferencePage[]
  target: string
}): DocsReferenceMatch | undefined => {
  const wanted = target.trim()

  if (!wanted || wanted.startsWith('#')) {
    return undefined
  }

  const others = pages.filter((page) => page.route !== currentRoute)
  const own = others.filter((page) => page.docsSetId === docsSetId)
  const foreign = others.filter((page) => page.docsSetId !== docsSetId)

  return bestMatch(wanted, own) ?? bestMatch(wanted, foreign)
}

/** `{ href, title }` for payload-markdown's `resolve.ref`. */
export const toResolvedReference = (match: DocsReferenceMatch | undefined): { href: string; title?: string } | undefined =>
  match ? { href: match.href, ...(match.entry.summary ? { title: match.entry.summary } : {}) } : undefined

/**
 * Resolves a target against one page as payload-markdown does on that page: `#id` names an entry
 * or heading id, anything else matches entries. Used where pmdocs renders text itself
 * (`llms-full.txt`).
 */
export const matchOnPage = (
  target: string,
  page: DocsReferencePage,
): { href: string; summary?: string } | undefined => {
  if (target.startsWith('#')) {
    const id = target.slice(1)
    const entry = page.outline.entries.find((candidate) => candidate.id === id)

    if (entry || page.outline.headings.some((heading) => heading.id === id)) {
      return { href: `${page.route}#${id}`, ...(entry?.summary ? { summary: entry.summary } : {}) }
    }

    return undefined
  }

  const match = bestMatch(target, [page])

  return match ? { href: match.href, ...(match.entry.summary ? { summary: match.entry.summary } : {}) } : undefined
}
