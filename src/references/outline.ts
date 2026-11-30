/**
 * The page outline: the structured part of a page's render result (headings and reference
 * entries) that the sync stores on each docs record, so other pages, the page chrome,
 * `llms-full.txt` and the MCP tools can use it without rendering the page again.
 *
 * Entries come from payload-markdown's `entries` (docs-table rows and standalone `:::entry`
 * blocks, payload-markdown 1.9 and later). The stored shape is generic: it keeps what an entry is
 * (name, path, kind, summary, version fields) and nothing specific to CLI or API docs.
 * Pure module: no Payload, no renderer import.
 */

export const DOCS_OUTLINE_VERSION = 1

export type DocsOutlineHeading = {
  depth: number
  id: string
  text: string
}

export type DocsOutlineEntry = {
  /** The field `deprecated` as authored, only when it says something (not blank, `—` or false). */
  deprecated?: string
  depth: number
  /** Explicit fact binding of the entry. */
  fact?: string
  /** The row id in the rendered page (exact, safe to link to). */
  id: string
  /** Path with `<…>` positionals removed (the binding key). */
  key: string
  /** Row kind (`option`, `command`, `field`, …), as `data-kind` shows it. */
  kind: string
  name: string
  /** Id of the parent row (tree tables, command options). */
  parent?: string
  path: string[]
  since?: string
  /** Plain text: inline Markdown and roles reduced to their text. */
  summary?: string
  /** The table the entry is a row of; absent for a standalone `:::entry`. */
  table?: {
    caption?: string
    /** The row kind the table's kind stands for (`commands` stands for `command`). */
    entry?: string
    id?: string
    kind: string
  }
}

export type DocsOutline = {
  entries: DocsOutlineEntry[]
  headings: DocsOutlineHeading[]
  version: typeof DOCS_OUTLINE_VERSION
}

/** A renderer entry (`payload-markdown/render` `DocEntry`), typed loosely: either package name may be installed. */
export type RenderedDocEntry = {
  depth?: number
  fact?: string
  fields?: Record<string, string>
  id: string
  key?: string
  kind?: string
  name: string
  parent?: string
  path?: string[]
  summary?: string
  synthetic?: boolean
  table?: { caption?: string; from?: string; id?: string; kind?: string }
  values?: Record<string, string>
}

/** What the outline needs to know about reference-table kinds (from payload-markdown's directive spec). */
export type DocsOutlineKinds = Record<string, { empty?: string[]; entry?: string }>

/** payload-markdown's built-in kinds (directive spec `docsTable.kinds`), for renderers without `getDirectiveSpec`. */
export const BUILT_IN_DOCS_KINDS: DocsOutlineKinds = {
  commands: { entry: 'command' },
  env: { entry: 'env' },
  errors: { entry: 'error' },
  'exit-codes': { entry: 'exit-code' },
  fields: { entry: 'field' },
  generic: { entry: 'entry' },
  matrix: { entry: 'row' },
  options: { entry: 'option' },
  params: { entry: 'param' },
  paths: { entry: 'path' },
  problems: { entry: 'problem' },
  returns: { entry: 'return' },
  terms: { entry: 'term' },
}

const DEFAULT_EMPTY_MARKS = ['—', '–', '-']
const FALSE_WORDS = new Set(['false', 'no', 'off'])
const MAX_TEXT = 500

const collapse = (value: string): string => value.replace(/\s+/g, ' ').trim()

const cap = (value: string): string => {
  const characters = Array.from(value)

  return characters.length > MAX_TEXT ? `${characters.slice(0, MAX_TEXT - 1).join('')}…` : value
}

/**
 * Inline Markdown as plain text, the way payload-markdown derives text: roles read as their
 * label, links as their text, code marks, emphasis, escapes and HTML tags removed.
 */
export const inlineMarkdownToText = (markdown: string): string => {
  // Escaped punctuation is literal text: hide it from the patterns below, restore it at the end.
  let text = markdown.replace(/\\([!"#$%&'()*+,\-./:;<=>?@[\\\]^_`{|}~])/g, (_, character: string) => `\uE000${character.charCodeAt(0)}\uE001`)

  // Roles, innermost first: :name[label]{attributes} -> label.
  for (let pass = 0; pass < 4; pass++) {
    const next = text.replace(/(^|[^\p{L}\p{N}_:\\]):([a-z][\w-]*)\[([^[\]]*)\](?:\{[^}\n]*\})?/gu, '$1$3')

    if (next === text) {
      break
    }

    text = next
  }

  return collapse(
    text
      .replace(/!\[([^\]]*)\]\([^)]*\)/g, '$1')
      .replace(/\[([^\]]*)\]\([^)]*\)/g, '$1')
      .replace(/\[([^\]]*)\]\[[^\]]*\]/g, '$1')
      .replace(/<[^>]+>/g, '')
      .replace(/(`+)(.*?)\1/g, '$2')
      .replace(/(\*\*|__)(.+?)\1/g, '$2')
      .replace(/(^|[^\w*])\*([^*\n]+)\*(?![\w*])/g, '$1$2')
      .replace(/\uE000(\d+)\uE001/g, (_, code: string) => String.fromCharCode(Number(code))),
  )
}

const fieldOf = (entry: RenderedDocEntry, key: string): string | undefined => {
  const value = entry.values?.[key] ?? entry.fields?.[key]

  return typeof value === 'string' && collapse(value) ? collapse(value) : undefined
}

/** A `deprecated` field that says something: not blank, not the kind's "no value" mark, not false. */
const deprecatedOf = (entry: RenderedDocEntry, kinds: DocsOutlineKinds): string | undefined => {
  const value = fieldOf(entry, 'deprecated')

  if (!value) {
    return undefined
  }

  const empty = kinds[entry.table?.kind ?? 'generic']?.empty ?? kinds.generic?.empty ?? DEFAULT_EMPTY_MARKS

  return empty.includes(value) || FALSE_WORDS.has(value.toLowerCase()) ? undefined : value
}

const stripPositionals = (text: string): string => collapse(text.replace(/<[^<>]*>/g, ' '))

const toOutlineEntry = (entry: RenderedDocEntry, kinds: DocsOutlineKinds): DocsOutlineEntry => {
  const path = Array.isArray(entry.path) && entry.path.length > 0 ? entry.path.map(String) : [entry.name]
  const summary = typeof entry.summary === 'string' ? cap(inlineMarkdownToText(entry.summary)) : ''
  const since = fieldOf(entry, 'since')
  const deprecated = deprecatedOf(entry, kinds)
  const tableKind = entry.table?.kind
  const rowKind = tableKind ? kinds[tableKind]?.entry : undefined

  return {
    ...(deprecated ? { deprecated: cap(deprecated) } : {}),
    depth: typeof entry.depth === 'number' ? entry.depth : 0,
    ...(entry.fact ? { fact: entry.fact } : {}),
    id: entry.id,
    name: entry.name,
    key: typeof entry.key === 'string' ? entry.key : stripPositionals(path.join(' ')),
    kind: entry.kind || 'entry',
    ...(entry.parent ? { parent: entry.parent } : {}),
    path,
    ...(since ? { since: cap(since) } : {}),
    ...(summary ? { summary } : {}),
    ...(tableKind
      ? {
          table: {
            ...(entry.table?.caption ? { caption: collapse(entry.table.caption) } : {}),
            ...(rowKind ? { entry: rowKind } : {}),
            ...(entry.table?.id ? { id: entry.table.id } : {}),
            kind: tableKind,
          },
        }
      : {}),
  }
}

/**
 * The outline of one rendered page. Synthetic tree parents (rows a tree table implies but does
 * not write) are left out: nothing links to them.
 */
export const toDocsOutline = (
  rendered: { entries?: unknown; headings?: unknown },
  kinds: DocsOutlineKinds = BUILT_IN_DOCS_KINDS,
): DocsOutline => {
  const entries = Array.isArray(rendered.entries) ? (rendered.entries as RenderedDocEntry[]) : []
  const headings = Array.isArray(rendered.headings) ? (rendered.headings as DocsOutlineHeading[]) : []

  return {
    entries: entries
      .filter((entry) => entry && typeof entry.id === 'string' && typeof entry.name === 'string' && !entry.synthetic)
      .map((entry) => toOutlineEntry(entry, kinds)),
    headings: headings
      .filter((heading) => heading && typeof heading.id === 'string' && typeof heading.text === 'string')
      .map((heading) => ({ id: heading.id, depth: Number(heading.depth) || 1, text: heading.text })),
    version: DOCS_OUTLINE_VERSION,
  }
}

/** Reference-table kinds from payload-markdown's directive spec (`docsTable.kinds`), or the built-in ones. */
export const docsOutlineKindsFromSpec = (spec: unknown): DocsOutlineKinds => {
  const kinds = (spec as { docsTable?: { kinds?: unknown } } | undefined)?.docsTable?.kinds

  if (!kinds || typeof kinds !== 'object') {
    return BUILT_IN_DOCS_KINDS
  }

  return Object.fromEntries(
    Object.entries(kinds as Record<string, { empty?: unknown; entry?: unknown }>).map(([name, kind]) => [
      name,
      {
        ...(Array.isArray(kind?.empty) ? { empty: kind.empty.filter((mark): mark is string => typeof mark === 'string') } : {}),
        ...(typeof kind?.entry === 'string' ? { entry: kind.entry } : {}),
      },
    ]),
  )
}

const isStringArray = (value: unknown): value is string[] =>
  Array.isArray(value) && value.every((item) => typeof item === 'string')

const optionalString = (value: unknown): string | undefined => (typeof value === 'string' && value ? value : undefined)

/**
 * A stored outline as read back from the database; undefined when the record has none (synced
 * before 1.5, or while sync checks were off) or it is not an outline this version understands.
 */
export const parseDocsOutline = (value: unknown): DocsOutline | undefined => {
  if (!value || typeof value !== 'object' || Array.isArray(value)) {
    return undefined
  }

  const outline = value as Record<string, unknown>

  if (outline.version !== DOCS_OUTLINE_VERSION || !Array.isArray(outline.entries) || !Array.isArray(outline.headings)) {
    return undefined
  }

  const entries: DocsOutlineEntry[] = []

  for (const item of outline.entries as Array<Record<string, unknown>>) {
    if (!item || typeof item.id !== 'string' || typeof item.name !== 'string' || !isStringArray(item.path)) {
      continue
    }

    const table = item.table && typeof item.table === 'object' ? (item.table as Record<string, unknown>) : undefined

    entries.push({
      ...(optionalString(item.deprecated) ? { deprecated: optionalString(item.deprecated) } : {}),
      depth: typeof item.depth === 'number' ? item.depth : 0,
      ...(optionalString(item.fact) ? { fact: optionalString(item.fact) } : {}),
      id: item.id,
      name: item.name,
      key: typeof item.key === 'string' ? item.key : '',
      kind: optionalString(item.kind) ?? 'entry',
      ...(optionalString(item.parent) ? { parent: optionalString(item.parent) } : {}),
      path: item.path,
      ...(optionalString(item.since) ? { since: optionalString(item.since) } : {}),
      ...(optionalString(item.summary) ? { summary: optionalString(item.summary) } : {}),
      ...(table && typeof table.kind === 'string'
        ? {
            table: {
              ...(optionalString(table.caption) ? { caption: optionalString(table.caption) } : {}),
              ...(optionalString(table.entry) ? { entry: optionalString(table.entry) } : {}),
              ...(optionalString(table.id) ? { id: optionalString(table.id) } : {}),
              kind: table.kind,
            },
          }
        : {}),
    })
  }

  const headings = (outline.headings as Array<Record<string, unknown>>).flatMap((heading) =>
    heading && typeof heading.id === 'string' && typeof heading.text === 'string'
      ? [{ id: heading.id, depth: typeof heading.depth === 'number' ? heading.depth : 1, text: heading.text }]
      : [],
  )

  return { entries, headings, version: DOCS_OUTLINE_VERSION }
}

/** Same outline (as stored): decides whether an unchanged page's stored outline needs a write. */
export const sameDocsOutline = (first: DocsOutline | undefined, second: DocsOutline | undefined): boolean =>
  JSON.stringify(first ?? null) === JSON.stringify(second ?? null)
