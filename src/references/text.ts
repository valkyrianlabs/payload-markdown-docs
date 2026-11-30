/**
 * Reference directives as plain Markdown, for text renderings of a page (`llms-full.txt`):
 * `:ref[…]` becomes a link to the entry it names (on the page, in the docs set, or in another
 * docs set), and `:::index` blocks (page or set scope) become the list of entries they show on
 * the page. Everything else stays as written. Pure module.
 */
import type { DocsReferencePage } from './match.js'

import { findIndexBlocks, findInlineRoles, splitSourceLines } from './markdown.js'
import { matchDocsReference, matchOnPage } from './match.js'
import { inlineMarkdownToText } from './outline.js'
import { renderSetIndexMarkdown } from './setIndex.js'

const codeSpan = (text: string): string => {
  const longest = Math.max(0, ...(text.match(/`+/g) ?? []).map((run) => run.length))
  const fence = '`'.repeat(longest + 1)

  return `${fence}${text}${fence}`
}

/** A label that is plain text (no inline Markdown) is shown as code, as the renderer does. */
const isPlainLabel = (label: string): boolean => !/[`*_[\]<>\\!:]/.test(label)

export const referencesToMarkdown = ({
  docsSetId,
  markdown,
  page,
  pages,
}: {
  docsSetId?: string
  markdown: string
  /** The page itself (its outline answers on-page references and page indexes). */
  page: DocsReferencePage
  /** Pages references may resolve to, in navigation order (own docs set first). */
  pages: readonly DocsReferencePage[]
}): string => {
  let text = markdown

  if (text.includes(':ref[')) {
    const lines = text.split('\n')
    const roles = findInlineRoles(text, ['ref'])

    // Right to left, so earlier offsets on the same line stay valid.
    for (const role of [...roles].reverse()) {
      const target = inlineMarkdownToText(role.attributes.to?.trim() ? role.attributes.to : role.label)
      const resolved =
        matchOnPage(target, page) ??
        (() => {
          const match = matchDocsReference({ currentRoute: page.route, docsSetId, pages, target })

          return match ? { href: match.href } : undefined
        })()
      const label = role.attributes.to === undefined && isPlainLabel(role.label) ? codeSpan(role.label) : role.label
      const replacement = resolved ? `[${label}](${resolved.href})` : role.label
      const line = lines[role.line]

      lines[role.line] = `${line.slice(0, role.start)}${replacement}${line.slice(role.end)}`
    }

    text = lines.join('\n')
  }

  if (!text.includes(':::index')) {
    return text
  }

  const blocks = findIndexBlocks(text)

  if (blocks.length === 0) {
    return text
  }

  const lines = splitSourceLines(text).map((line) => line.text)
  const output: string[] = []
  let cursor = 0

  for (const block of blocks) {
    output.push(...lines.slice(cursor, block.start))

    const scope = block.marker.attributes.scope?.trim() === 'set' ? 'set' : 'page'
    const ownSet = pages.filter((candidate) => candidate.docsSetId === docsSetId)
    const inner = block.end > block.start ? lines.slice(block.start + 1, block.end) : []

    output.push(
      ...renderSetIndexMarkdown({
        currentRoute: undefined,
        marker: block.marker,
        pages: scope === 'set' ? (ownSet.length > 0 ? ownSet : [page]) : [page],
      }),
    )

    if (inner.some((line) => line.trim())) {
      output.push('', ...inner)
    }

    cursor = block.end + 1
  }

  output.push(...lines.slice(cursor))

  return output.join('\n')
}
