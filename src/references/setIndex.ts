/**
 * `:::index{scope="set"}`: the entry index of a whole docs set. payload-markdown's `:::index`
 * lists the entries of its own page; with `scope="set"` pmdocs lists the entries of every page
 * of the docs set, from the outlines the sync stored, with the same filters (`kind`, `since`,
 * `deprecated`, `sort`) and label.
 *
 * - Pages render it as Markdown: a list of links grouped by page (and by table caption), so it
 *   reads the same in `llms-full.txt` and needs no client code.
 * - The sync checks the block like a page index (payload-markdown validates its attributes) but
 *   without `scope`, which payload-markdown does not know, and without `index-empty`, which is
 *   about the page.
 *
 * `scope="page"` is the default and leaves the block to payload-markdown. Pure module.
 */
import type { DocsReferencePage } from './match.js'
import type { DocsOutlineEntry } from './outline.js'

import { findIndexBlocks, type IndexMarker, splitSourceLines, withoutScopeAttribute } from './markdown.js'
import { BUILT_IN_DOCS_KINDS, inlineMarkdownToText } from './outline.js'

export type IndexScope = 'page' | 'set'

const scopeOf = (marker: IndexMarker): IndexScope | undefined => {
  const scope = marker.attributes.scope?.trim()

  return scope === 'set' || scope === 'page' ? scope : undefined
}

/** Whether the Markdown has a `:::index` block with `scope="set"`. */
export const hasSetIndex = (markdown: string): boolean =>
  markdown.includes(':::index') && findIndexBlocks(markdown).some((block) => scopeOf(block.marker) === 'set')

/**
 * The Markdown payload-markdown renders for the sync checks: `scope="set"` and `scope="page"`
 * removed from `:::index` markers (line for line, so positions do not move). `setIndexLines` are
 * the 1-based lines of set-scope markers, whose `index-empty` findings do not apply.
 */
export const stripIndexScopes = (markdown: string): { markdown: string; setIndexLines: Set<number> } => {
  const setIndexLines = new Set<number>()

  if (!markdown.includes(':::index')) {
    return { markdown, setIndexLines }
  }

  const lines = markdown.split('\n')

  for (const block of findIndexBlocks(markdown)) {
    const scope = scopeOf(block.marker)

    if (!scope) {
      continue
    }

    lines[block.start] = withoutScopeAttribute(lines[block.start], block.marker)

    if (scope === 'set') {
      setIndexLines.add(block.start + 1)
    }
  }

  return { markdown: lines.join('\n'), setIndexLines }
}

const FALSE_WORDS = new Set(['false', 'no', 'off'])

const truthy = (value: string | undefined): boolean =>
  value !== undefined && !FALSE_WORDS.has(value.trim().toLowerCase())

/** Which row kind each table kind stands for: the built-in kinds plus those the outlines record. */
const kindMap = (pages: readonly DocsReferencePage[]): Map<string, string> => {
  const map = new Map(Object.entries(BUILT_IN_DOCS_KINDS).flatMap(([name, kind]) => (kind.entry ? [[name, kind.entry]] : [])))

  for (const page of pages) {
    for (const entry of page.outline.entries) {
      if (entry.table?.entry) {
        map.set(entry.table.kind, entry.table.entry)
      }
    }
  }

  return map
}

export type SetIndexFilter = {
  deprecated: boolean
  kinds?: string[]
  since?: string
  sort: 'name' | 'source'
}

export const toSetIndexFilter = (marker: IndexMarker): SetIndexFilter => {
  const kinds = (marker.attributes.kind ?? '')
    .split(',')
    .map((kind) => kind.trim())
    .filter(Boolean)

  return {
    deprecated: 'deprecated' in marker.attributes && truthy(marker.attributes.deprecated || 'true'),
    ...(kinds.length > 0 ? { kinds } : {}),
    ...(marker.attributes.since?.trim() ? { since: marker.attributes.since.trim() } : {}),
    sort: marker.attributes.sort?.trim() === 'name' ? 'name' : 'source',
  }
}

/** The entries of `pages` an index lists, grouped by page and table, in navigation and document order. */
export const selectSetIndexGroups = (
  pages: readonly DocsReferencePage[],
  filter: SetIndexFilter,
): Array<{ caption?: string; entries: DocsOutlineEntry[]; page: DocsReferencePage }> => {
  const kinds = kindMap(pages)
  const matches = (entry: DocsOutlineEntry) =>
    (!filter.kinds || filter.kinds.some((kind) => kind === entry.kind || kinds.get(kind) === entry.kind)) &&
    (!filter.since || entry.since === filter.since) &&
    (!filter.deprecated || entry.deprecated !== undefined)
  const groups: Array<{ caption?: string; entries: DocsOutlineEntry[]; page: DocsReferencePage }> = []

  for (const page of pages) {
    const byTable = new Map<string, { caption?: string; entries: DocsOutlineEntry[]; page: DocsReferencePage }>()

    for (const entry of page.outline.entries.filter(matches)) {
      const key = entry.table ? `table:${entry.table.id ?? ''}:${entry.table.caption ?? ''}:${entry.table.kind}` : 'standalone'
      let group = byTable.get(key)

      if (!group) {
        group = { ...(entry.table?.caption ? { caption: entry.table.caption } : {}), entries: [], page }
        byTable.set(key, group)
        groups.push(group)
      }

      group.entries.push(entry)
    }
  }

  if (filter.sort === 'name') {
    for (const group of groups) {
      group.entries.sort((first, second) => first.name.localeCompare(second.name, 'en', { numeric: true, sensitivity: 'base' }))
    }
  }

  return groups
}

const escapeMarkdown = (text: string): string => text.replace(/([\\`*_[\]<>|~#!:])/g, '\\$1')

const codeSpan = (text: string): string => {
  const longest = Math.max(0, ...(text.match(/`+/g) ?? []).map((run) => run.length))
  const fence = '`'.repeat(longest + 1)
  const pad = text.startsWith('`') || text.endsWith('`') ? ' ' : ''

  return `${fence}${pad}${text}${pad}${fence}`
}

const linkDestination = (href: string): string => (/[\s()<>]/.test(href) ? `<${href.replace(/[<>]/g, encodeURIComponent)}>` : href)

/** One set index as Markdown. */
export const renderSetIndexMarkdown = ({
  currentRoute,
  marker,
  pages,
}: {
  currentRoute?: string
  marker: IndexMarker
  pages: readonly DocsReferencePage[]
}): string[] => {
  const groups = selectSetIndexGroups(pages, toSetIndexFilter(marker))
  const label = (marker.label !== undefined && marker.label.trim() ? marker.label : marker.attributes.title)?.trim()
  const lines: string[] = []

  if (label) {
    lines.push(`**${inlineMarkdownToText(label)}**`, '')
  }

  if (groups.length === 0) {
    lines.push('*No entries.*')

    return lines
  }

  for (const group of groups) {
    const route = group.page.route
    const pageTitle = escapeMarkdown(group.page.title ?? route)
    const pageLink = route === currentRoute ? pageTitle : `[${pageTitle}](${linkDestination(route)})`

    lines.push(`${pageLink}${group.caption ? ` · ${escapeMarkdown(group.caption)}` : ''}`, '')

    for (const entry of group.entries) {
      const href = route === currentRoute ? `#${entry.id}` : `${route}#${entry.id}`

      lines.push(
        `- [${codeSpan(entry.name)}](${linkDestination(href)})${entry.summary ? ` — ${escapeMarkdown(entry.summary)}` : ''}`,
      )
    }

    lines.push('')
  }

  while (lines.at(-1) === '') {
    lines.pop()
  }

  return lines
}

/**
 * The Markdown a page renders: every `:::index{scope="set"}` block replaced by the set's index
 * (authored content inside the block follows it, as payload-markdown does for page indexes), and
 * `scope="page"` removed. `pages` are the docs set's pages in navigation order, current page
 * included.
 */
export const expandSetIndexes = ({
  currentRoute,
  markdown,
  pages,
}: {
  currentRoute?: string
  markdown: string
  pages: readonly DocsReferencePage[]
}): string => {
  if (!markdown.includes(':::index')) {
    return markdown
  }

  const blocks = findIndexBlocks(markdown).filter((block) => scopeOf(block.marker))

  if (blocks.length === 0) {
    return markdown
  }

  const lines = splitSourceLines(markdown).map((line) => line.text)
  const output: string[] = []
  let cursor = 0

  for (const block of blocks) {
    output.push(...lines.slice(cursor, block.start))

    if (scopeOf(block.marker) === 'page') {
      output.push(withoutScopeAttribute(lines[block.start], block.marker))
      cursor = block.start + 1
      continue
    }

    const inner = block.end > block.start ? lines.slice(block.start + 1, block.end) : []

    output.push(...renderSetIndexMarkdown({ currentRoute, marker: block.marker, pages }), '')

    if (inner.some((line) => line.trim())) {
      output.push(...inner, '')
    }

    cursor = block.end + 1
  }

  output.push(...lines.slice(cursor))

  return output.join('\n')
}
