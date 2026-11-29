/**
 * The small part of directive syntax pmdocs reads itself: `:::index` markers (for set scope) and
 * inline roles (for `llms-full.txt`), outside code. It follows payload-markdown's rules for where
 * directives are recognised (directive spec `constraints`, `inline`): container markers start a
 * line, roles never match in code spans or fenced code, `\:` escapes a role. Pure module.
 */

export type DirectiveAttributes = Record<string, string>

/** One line of the document with whether it is inside fenced code. */
type SourceLine = { code: boolean; text: string }

const FENCE = /^ {0,3}(`{3,}|~{3,})/

export const splitSourceLines = (markdown: string): SourceLine[] => {
  const lines: SourceLine[] = []
  let fence: string | undefined

  for (const text of markdown.split('\n')) {
    const match = FENCE.exec(text)

    if (fence) {
      lines.push({ code: true, text })

      if (match && match[1][0] === fence[0] && match[1].length >= fence.length && !text.slice(match[0].length).trim()) {
        fence = undefined
      }

      continue
    }

    if (match && !(match[1][0] === '`' && text.slice(match[0].length).includes('`'))) {
      fence = match[1]
      lines.push({ code: true, text })
      continue
    }

    lines.push({ code: false, text })
  }

  return lines
}

/** The index after a balanced `[…]` that starts at `start`, or -1. */
const closeBrackets = (text: string, start: number): number => {
  let depth = 0

  for (let index = start; index < text.length; index++) {
    const character = text[index]

    if (character === '\\') {
      index++
      continue
    }

    if (character === '[') {
      depth++
    } else if (character === ']') {
      depth--

      if (depth === 0) {
        return index + 1
      }
    }
  }

  return -1
}

/** `{…}` attributes: `key="value"`, `key='value'`, `key=value`, bare `key`, `#id`, `.class`. */
export const parseDirectiveAttributes = (text: string): DirectiveAttributes => {
  const attributes: DirectiveAttributes = {}
  const pattern = /([#.])([^\s#.{}"'=]+)|([^\s{}"'=#.][^\s{}"'=]*)(?:=(?:"([^"]*)"|'([^']*)'|([^\s"'{}]+)))?/g

  for (const match of text.matchAll(pattern)) {
    if (match[1] === '#') {
      attributes.id = match[2]
    } else if (match[1] === '.') {
      attributes.class = attributes.class ? `${attributes.class} ${match[2]}` : match[2]
    } else if (match[3]) {
      attributes[match[3]] = match[4] ?? match[5] ?? match[6] ?? ''
    }
  }

  return attributes
}

export type IndexMarker = {
  attributes: DirectiveAttributes
  /** Text between `{` and `}` as written. */
  attributesSource?: string
  label?: string
}

/** A `:::index[label]{attributes}` marker line, or undefined. */
export const parseIndexMarker = (line: string): IndexMarker | undefined => {
  if (!line.startsWith(':::index')) {
    return undefined
  }

  let rest = line.slice(':::index'.length)
  let label: string | undefined

  if (rest.startsWith('[')) {
    const end = closeBrackets(rest, 0)

    if (end < 0) {
      return undefined
    }

    label = rest.slice(1, end - 1)
    rest = rest.slice(end)
  }

  let attributesSource: string | undefined

  if (rest.startsWith('{')) {
    const end = rest.lastIndexOf('}')

    if (end < 0) {
      return undefined
    }

    attributesSource = rest.slice(1, end)
    rest = rest.slice(end + 1)
  }

  if (rest.trim() !== '') {
    return undefined
  }

  return {
    attributes: attributesSource === undefined ? {} : parseDirectiveAttributes(attributesSource),
    ...(attributesSource !== undefined ? { attributesSource } : {}),
    ...(label !== undefined ? { label } : {}),
  }
}

export type IndexBlock = {
  /** 0-based line of the closing `:::` (equal to `start` when the block never closes). */
  end: number
  marker: IndexMarker
  /** 0-based line of the marker. */
  start: number
}

const OPENER = /^:::[A-Z]/i

/** `:::index` blocks outside code, with where each closes. */
export const findIndexBlocks = (markdown: string): IndexBlock[] => {
  const lines = splitSourceLines(markdown)
  const blocks: IndexBlock[] = []

  for (let index = 0; index < lines.length; index++) {
    const line = lines[index]
    const marker = line.code ? undefined : parseIndexMarker(line.text)

    if (!marker) {
      continue
    }

    let depth = 1
    let end = index

    for (let next = index + 1; next < lines.length; next++) {
      if (lines[next].code) {
        continue
      }

      const text = lines[next].text.trimEnd()

      if (text === ':::') {
        depth--
      } else if (OPENER.test(text)) {
        depth++
      }

      if (depth === 0) {
        end = next
        break
      }
    }

    blocks.push({ end, marker, start: index })
    index = end
  }

  return blocks
}

/** The marker with `scope` removed, otherwise as written. */
export const withoutScopeAttribute = (line: string, marker: IndexMarker): string => {
  if (marker.attributesSource === undefined) {
    return line
  }

  const source = marker.attributesSource
    .replace(/(^|\s)scope=(?:"[^"]*"|'[^']*'|[^\s"'{}]+)/, '$1')
    .replace(/\s+/g, ' ')
    .trim()
  const start = line.indexOf('{', ':::index'.length + (marker.label !== undefined ? marker.label.length + 2 : 0))

  return `${line.slice(0, start)}${source ? `{${source}}` : ''}`
}

export type InlineRole = {
  attributes: DirectiveAttributes
  /** Offset just after the role (after `]`, or after `}` when it has attributes). */
  end: number
  /** The label as written. */
  label: string
  /** 0-based line. */
  line: number
  name: string
  /** Offset of the `:` in the line. */
  start: number
}

const ROLE_START = /:([a-z][a-z-]*)\[/g

/** Ranges of code spans in one line (backtick strings of equal length). */
const codeSpans = (text: string): Array<[number, number]> => {
  const spans: Array<[number, number]> = []
  const pattern = /`+/g
  let open: null | RegExpExecArray = null

  for (let match = pattern.exec(text); match; match = pattern.exec(text)) {
    if (!open) {
      open = match
    } else if (match[0].length === open[0].length) {
      spans.push([open.index, match.index + match[0].length])
      open = null
    }
  }

  return spans
}

/** Inline roles with the given names outside code, per line (roles never span lines). */
export const findInlineRoles = (markdown: string, names: readonly string[]): InlineRole[] => {
  const roles: InlineRole[] = []

  splitSourceLines(markdown).forEach((line, lineIndex) => {
    if (line.code || /^\s*:{2,}[A-Z]/i.test(line.text)) {
      return
    }

    const spans = codeSpans(line.text)

    for (const match of line.text.matchAll(ROLE_START)) {
      const start = match.index ?? 0
      const before = start > 0 ? line.text[start - 1] : ''

      if (!names.includes(match[1]) || /[\p{L}\p{N}_:\\]/u.test(before) || spans.some(([from, to]) => start >= from && start < to)) {
        continue
      }

      const labelStart = start + match[1].length + 1
      const labelEnd = closeBrackets(line.text, labelStart)

      if (labelEnd < 0) {
        continue
      }

      let end = labelEnd
      let attributes: DirectiveAttributes = {}

      if (line.text[labelEnd] === '{') {
        const close = line.text.indexOf('}', labelEnd)

        if (close < 0) {
          continue
        }

        attributes = parseDirectiveAttributes(line.text.slice(labelEnd + 1, close))
        end = close + 1
      }

      // `:ref[x](/url)` is a Markdown link, not a role.
      if (line.text[end] === '(' && end === labelEnd) {
        continue
      }

      roles.push({ name: match[1], attributes, end, label: line.text.slice(labelStart + 1, labelEnd - 1), line: lineIndex, start })
    }
  })

  return roles
}
