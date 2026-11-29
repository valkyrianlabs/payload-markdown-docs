import { renderMarkdown } from 'payload-markdown/render'
import { describe, expect, it } from 'vitest'

import type { DocsReferencePage } from './match.js'
import type { DocsOutline, DocsOutlineEntry } from './outline.js'

import { findIndexBlocks, findInlineRoles, parseDirectiveAttributes } from './markdown.js'
import { matchDocsReference, scoreReferenceEntry } from './match.js'
import { inlineMarkdownToText, parseDocsOutline, toDocsOutline } from './outline.js'
import { expandSetIndexes, stripIndexScopes } from './setIndex.js'
import { referencesToMarkdown } from './text.js'

const entry = (overrides: Partial<DocsOutlineEntry> & Pick<DocsOutlineEntry, 'id' | 'name'>): DocsOutlineEntry => ({
  depth: 0,
  key: overrides.name,
  kind: 'option',
  path: [overrides.name],
  ...overrides,
})

const page = (route: string, entries: DocsOutlineEntry[], extra: Partial<DocsReferencePage> = {}): DocsReferencePage => ({
  docsSetId: 'set-1',
  outline: { entries, headings: [], version: 1 },
  route,
  title: route.split('/').at(-1),
  ...extra,
})

const mode = entry({
  id: 'orbit-prune-mode',
  name: '--mode',
  key: '--mode',
  summary: 'How to prune.',
  table: { caption: 'orbit prune', entry: 'option', kind: 'options' },
})

describe('page outlines', () => {
  it('keeps what payload-markdown reports about entries, generically, without synthetic tree parents', async () => {
    const markdown = [
      '# Config',
      '',
      '## Keys',
      '',
      '::docs-table[config]{kind="fields" tree="."}',
      '| Key | Default | Summary |',
      '| --- | --- | --- |',
      '| `sync.interval` | `5m` | How often, in **minutes**. :since[2.1] |',
      '',
      ':::entry[orbit sync]{kind="command" deprecated="—"}',
      'Sync now.',
      ':::',
      '',
      ':::entry[orbit gc]{kind="command" deprecated}',
      'Collect garbage.',
      ':::',
    ].join('\n')
    const outline = toDocsOutline(await renderMarkdown(markdown, { settings: false }))

    expect(outline.headings).toEqual([
      { id: 'config', depth: 1, text: 'Config' },
      { id: 'keys', depth: 2, text: 'Keys' },
    ])
    // `sync` is a synthetic parent of `sync.interval`: left out.
    expect(outline.entries.map(({ id }) => id)).toEqual(['config-sync-interval', 'orbit-sync', 'orbit-gc'])
    expect(outline.entries[0]).toMatchObject({
      name: 'sync.interval',
      kind: 'field',
      path: ['sync', 'interval'],
      since: '2.1',
      summary: 'How often, in minutes. 2.1',
      table: { caption: 'config', entry: 'field', kind: 'fields' },
    })
    // The kind's empty mark is not a deprecation; a bare attribute is.
    expect(outline.entries[1].deprecated).toBeUndefined()
    expect(outline.entries[2].deprecated).toBe('true')
  })

  it('reads stored outlines back, and refuses anything else', () => {
    const outline: DocsOutline = { entries: [mode], headings: [{ id: 'a', depth: 2, text: 'A' }], version: 1 }

    expect(parseDocsOutline(JSON.parse(JSON.stringify(outline)))).toEqual(outline)
    expect(parseDocsOutline(null)).toBeUndefined()
    expect(parseDocsOutline({ entries: [], headings: [], version: 2 })).toBeUndefined()
    expect(parseDocsOutline({ entries: [{ id: 1 }], headings: [], version: 1 })).toEqual({ entries: [], headings: [], version: 1 })
  })

  it('reduces inline Markdown to text like the renderer', () => {
    expect(inlineMarkdownToText('Press :kbd[Ctrl+C] to stop `orbit` **now** [docs](/x) \\*really\\*.')).toBe(
      'Press Ctrl+C to stop orbit now docs *really*.',
    )
  })
})

describe(':ref matching across pages', () => {
  // The rules payload-markdown publishes (directive spec inline.ref), on other pages' outlines.
  it('scores like payload-markdown: fact id, key, then caption and path suffixes covering the name', () => {
    expect(scoreReferenceEntry('--mode', mode)).toBe(0)
    expect(scoreReferenceEntry('prune --mode', mode)).toBe(1)
    expect(scoreReferenceEntry('orbit prune --mode', mode)).toBe(0)
    expect(scoreReferenceEntry('mode', mode)).toBeUndefined()
    expect(scoreReferenceEntry('orbit prune <path> --mode', mode)).toBe(0)
    expect(scoreReferenceEntry('cli:prune.mode', { ...mode, fact: 'cli:prune.mode' })).toBe(-1)
  })

  it('prefers the own docs set, then the best score, then navigation order; never the page itself or #ids', () => {
    const other = page('/other/cli', [{ ...mode, id: 'other-mode' }], { docsSetId: 'set-2' })
    const pages = [page('/docs/a', [entry({ id: 'a-mode', name: '--mode', path: ['--mode'] })]), page('/docs/cli', [mode]), other]

    expect(matchDocsReference({ currentRoute: '/docs/x', docsSetId: 'set-1', pages, target: 'orbit prune --mode' })?.href).toBe(
      '/docs/cli#orbit-prune-mode',
    )
    // Equal scores: the first page in navigation order.
    expect(matchDocsReference({ currentRoute: '/docs/x', docsSetId: 'set-1', pages, target: '--mode' })?.href).toBe('/docs/a#a-mode')
    expect(matchDocsReference({ currentRoute: '/docs/a', docsSetId: 'set-1', pages, target: '--mode' })?.href).toBe(
      '/docs/cli#orbit-prune-mode',
    )
    // Only another docs set has it.
    expect(
      matchDocsReference({ currentRoute: '/docs/x', docsSetId: 'set-1', pages: [other], target: 'prune --mode' })?.href,
    ).toBe('/other/cli#other-mode')
    expect(matchDocsReference({ docsSetId: 'set-1', pages, target: '#orbit-prune-mode' })).toBeUndefined()
  })
})

describe('directive scanning', () => {
  it('finds roles outside code, honouring escapes, word boundaries and links', () => {
    const markdown = [
      'See :ref[a] and :ref[`b c`]{to="b c"}, not `:ref[x]`, \\:ref[y], a:ref[z] or :ref[w](/url).',
      '```md',
      ':ref[in code]',
      '```',
      ':::callout[:ref[marker label]]',
    ].join('\n')

    expect(findInlineRoles(markdown, ['ref']).map(({ attributes, label }) => ({ attributes, label }))).toEqual([
      { attributes: {}, label: 'a' },
      { attributes: { to: 'b c' }, label: '`b c`' },
    ])
  })

  it('parses directive attributes', () => {
    expect(parseDirectiveAttributes('kind="option" scope=set #all .wide deprecated since=\'1.2\'')).toEqual({
      id: 'all',
      class: 'wide',
      deprecated: '',
      kind: 'option',
      scope: 'set',
      since: '1.2',
    })
  })

  it('finds :::index blocks and where they close, outside code', () => {
    const markdown = ['```', ':::index', '```', ':::index{scope="set"}', ':::', 'text', ':::index[X]', ':::note', ':::', ':::'].join('\n')

    expect(findIndexBlocks(markdown).map(({ end, start }) => [start, end])).toEqual([
      [3, 4],
      [6, 9],
    ])
  })
})

describe('set indexes', () => {
  const pages = [
    page('/docs/cli', [mode, entry({ id: 'orbit-sync', name: 'orbit sync', kind: 'command', since: '1.2', summary: 'Sync *now*.' })], {
      title: 'CLI',
    }),
    page('/docs/config', [entry({ id: 'config-port', name: 'port', deprecated: '2.0', kind: 'field', table: { caption: 'config', entry: 'field', kind: 'fields' } })], {
      title: 'Config',
    }),
  ]

  it('removes scope line for line for the sync checks and remembers set-scope markers', () => {
    const markdown = 'Intro\n\n:::index[All]{kind="option" scope="set" sort="name"}\n:::\n\n:::index{scope="page"}\n:::\n\n`:::index{scope="set"}`\n'
    const stripped = stripIndexScopes(markdown)

    expect(stripped.markdown).toBe('Intro\n\n:::index[All]{kind="option" sort="name"}\n:::\n\n:::index\n:::\n\n`:::index{scope="set"}`\n')
    expect([...stripped.setIndexLines]).toEqual([3])
  })

  it('lists the entries of every page as links, grouped by page and table, with the page index filters', () => {
    const expanded = expandSetIndexes({
      currentRoute: '/docs/cli',
      markdown: ':::index[Options and commands]{kind="options, command" scope="set"}\n:::\n\n:::index{scope="set" deprecated}\n:::\n',
      pages,
    })

    expect(expanded).toBe(
      [
        '**Options and commands**',
        '',
        'CLI · orbit prune',
        '',
        '- [`--mode`](#orbit-prune-mode) — How to prune.',
        '',
        'CLI',
        '',
        '- [`orbit sync`](#orbit-sync) — Sync \\*now\\*.',
        '',
        '',
        '[Config](/docs/config) · config',
        '',
        '- [`port`](/docs/config#config-port)',
        '',
        '',
      ].join('\n'),
    )
    expect(expandSetIndexes({ markdown: ':::index{scope="set" since="9"}\n:::', pages })).toBe('*No entries.*\n')
  })

  it('renders as Markdown payload-markdown accepts without findings', async () => {
    const markdown = expandSetIndexes({ markdown: ':::index{kind="option" scope="set"}\n:::\n', pages })
    const result = await renderMarkdown(markdown, { settings: false })

    expect(result.diagnostics).toEqual([])
    expect(result.links.map(({ url }) => url)).toEqual(['/docs/cli', '/docs/cli#orbit-prune-mode'])
  })
})

describe('text renderings (llms-full.txt)', () => {
  it('turns :ref into links and :::index into entry lists', () => {
    const guide = page('/docs/guide', [], { outline: { entries: [], headings: [{ id: 'setup', depth: 2, text: 'Setup' }], version: 1 } })
    const pages = [page('/docs/cli', [mode], { title: 'CLI' }), guide]

    expect(
      referencesToMarkdown({
        docsSetId: 'set-1',
        markdown: 'Use :ref[prune --mode], :ref[the mode]{to="--mode"}, :ref[#setup] and :ref[nothing].\n\n:::index{scope="set"}\n:::',
        page: guide,
        pages,
      }),
    ).toBe(
      [
        'Use [`prune --mode`](/docs/cli#orbit-prune-mode), [the mode](/docs/cli#orbit-prune-mode), [`#setup`](/docs/guide#setup) and nothing.',
        '',
        '[CLI](/docs/cli) · orbit prune',
        '',
        '- [`--mode`](/docs/cli#orbit-prune-mode) — How to prune.',
      ].join('\n'),
    )
  })
})
