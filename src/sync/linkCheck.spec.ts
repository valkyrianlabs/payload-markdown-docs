import { extractHeadingAnchors, renderMarkdown } from 'payload-markdown/render'
import { describe, expect, it } from 'vitest'

import type { DocsLinkDocsSet } from '../routing/docsLinks.js'
import type { DocsAnchorPage, DocsAnchorSource } from './linkCheck.js'

import { rewritePayloadMarkdownDocsLinksWithMap } from '../routing/docsLinks.js'
import { checkDocsPageLinks, createDocsLinkIndex, createHeadingAnchorSource } from './linkCheck.js'
import { validateDocsManifest } from './validate.js'

const docsRoot: DocsLinkDocsSet = { productRoute: '/docs', routeBase: '/docs', routeMode: 'docs-root' }
const productNested: DocsLinkDocsSet = {
  productRoute: '/tools/widget',
  routeBase: '/tools/widget/docs',
  routeMode: 'product-nested',
}

/** Validates the files like the sync endpoint (routes, slugs), then checks one page's links. */
const check = async ({
  anchorSources = [createHeadingAnchorSource(extractHeadingAnchors)],
  assets = [],
  docsSet = docsRoot,
  files,
  page,
}: {
  anchorSources?: DocsAnchorSource[]
  assets?: string[]
  docsSet?: DocsLinkDocsSet
  files: Record<string, string>
  page: string
}) => {
  const validation = validateDocsManifest(
    {
      files: Object.entries(files).map(([path, content]) => ({ content, path })),
      source: { id: 'widget' },
      version: 1,
    },
    { routeBase: docsSet.routeBase },
  )

  if (!validation.ok) {
    throw new Error(JSON.stringify(validation.issues))
  }

  const pages: DocsAnchorPage[] = validation.data.files.map((file) => ({
    content: file.content,
    path: file.path,
    route: file.route,
  }))
  const file = validation.data.files.find((candidate) => candidate.path === page)!
  const { markdown, rewrites } = rewritePayloadMarkdownDocsLinksWithMap({
    doc: { sourcePath: file.path },
    docsSet,
    markdown: file.content,
  })
  const rendered = await renderMarkdown(markdown, { settings: false })
  const self = pages.find((candidate) => candidate.path === page)!

  self.rendered = { headings: rendered.headings }

  return checkDocsPageLinks({
    index: createDocsLinkIndex({ anchorSources, docsSet, pages, routes: assets }),
    lineOffset: file.bodyLineOffset,
    links: rendered.links,
    markdown,
    page: self,
    rewrites,
    severity: 'warning',
    source: file.content,
  })
}

const codes = (diagnostics: Awaited<ReturnType<typeof check>>) =>
  diagnostics.map((diagnostic) => `${diagnostic.code} ${diagnostic.line}:${diagnostic.column ?? '-'}`)

describe('sync link and anchor checks', () => {
  it('resolves relative ./ and ../ links, index.md and the set root like docs pages do', async () => {
    const result = await check({
      files: {
        'guide/index.md': '# Guide\n\n## Overview\n',
        'guide/install.md': [
          '# Install',
          '',
          '[guide](./index.md) [guide dir](./) [guide again](../guide/index.md#overview)',
          '[root](../index.md) [root dir](..) [set root](/) [absolute](/docs/guide/install#install)',
          '[sibling](./missing.md) [up](../nope.md#x)',
        ].join('\n'),
        'index.md': '# Home\n',
      },
      page: 'guide/install.md',
    })

    expect(codes(result)).toEqual(['broken_link 5:11', 'broken_link 5:30'])
    expect(result[1].message).toBe(
      'Link "../nope.md#x" goes to /docs/nope, which no page or file of this docs set serves after this sync.',
    )
  })

  it('uses slug overrides: the route changes, links written to the file name break', async () => {
    const result = await check({
      files: {
        'index.md': '# Home\n\n[by route](/docs/reference/api) [by file](./reference/api-reference.md)\n',
        'reference/api-reference.md': '---\nslug: api\n---\n# API\n',
      },
      page: 'index.md',
    })

    expect(codes(result)).toEqual(['broken_link 3:43'])
  })

  it('checks fragments against heading ids on the same page and on target pages', async () => {
    const result = await check({
      files: {
        'a.md': '# Page A\n\n## Duplicate\n\n## Duplicate\n\n### `code` *Heading*\n',
        'index.md': [
          '---',
          'title: Home',
          '---',
          '# Home',
          '',
          '[ok](#home) [bad](#homes) [encoded](./a.md#code-heading) [dup](a.md#duplicate-1)',
          '[missing dup](a.md#duplicate-2) [empty](#) [query](./a.md?tab=1#page-a)',
        ].join('\n'),
      },
      page: 'index.md',
    })

    // Line numbers count the frontmatter.
    expect(codes(result)).toEqual(['broken_anchor 6:19', 'broken_anchor 7:15'])
    expect(result.map((diagnostic) => diagnostic.message)).toEqual([
      'Link "#homes" goes to #homes, but this page has no heading with that id.',
      'Link "a.md#duplicate-2" goes to #duplicate-2 on /docs/a, but that page has no heading with that id.',
    ])
  })

  it('leaves external URLs, images and protocol-relative links alone and accepts asset routes', async () => {
    const result = await check({
      assets: ['/docs/llms.txt'],
      files: {
        'index.md': [
          '# Home',
          '',
          '[ext](https://example.com/missing#x) [mail](mailto:a@b.c) [proto](//cdn.example.com/x)',
          '![img](./missing.png) [llms](/docs/llms.txt) [file](./download.pdf)',
        ].join('\n'),
      },
      page: 'index.md',
    })

    expect(codes(result)).toEqual(['broken_link 4:53'])
    expect(result[0].message).toContain('/docs/download.pdf')
  })

  it('re-roots absolute links under the docs set, as the page rewriter does', async () => {
    const result = await check({
      files: { 'guide/index.md': '# Guide\n', 'index.md': '# Home\n\n[pricing](/pricing) [guide](/guide/)\n' },
      page: 'index.md',
    })

    expect(result.map((diagnostic) => diagnostic.message)).toEqual([
      'Link "/pricing" goes to /docs/pricing, which no page or file of this docs set serves after this sync.',
    ])
  })

  it('resolves product-nested links through the product route aliases', async () => {
    const result = await check({
      docsSet: productNested,
      files: {
        'guide/setup.md': '# Setup\n\n## Steps\n',
        'index.md':
          '# Widget\n\n[setup](./guide/setup.md#steps) [alias](/tools/widget/guide/setup) [product](/tools/widget) [docs](/tools/widget/docs/guide/setup#nope)\n',
      },
      page: 'index.md',
    })

    expect(result.map((diagnostic) => diagnostic.code)).toEqual(['broken_anchor'])
    expect(result[0].message).toContain('#nope on /tools/widget/docs/guide/setup')
  })

  it('takes anchor ids from every configured source (for example table rows later)', async () => {
    const rows: DocsAnchorSource = {
      name: 'rows',
      collect: (page) => (page.path === 'cli.md' ? ['row-push'] : undefined),
    }
    const files = {
      'cli.md': '# CLI\n',
      'index.md': '# Home\n\n[push](./cli.md#row-push) [pull](./cli.md#row-pull)\n',
    }

    expect(codes(await check({ files, page: 'index.md' }))).toEqual(['broken_anchor 3:8', 'broken_anchor 3:34'])
    expect(
      codes(
        await check({
          anchorSources: [createHeadingAnchorSource(extractHeadingAnchors), rows],
          files,
          page: 'index.md',
        }),
      ),
    ).toEqual(['broken_anchor 3:34'])
  })

  it('names links the rewriter left alone, and reports code spans and fences as text', async () => {
    const result = await check({
      files: {
        'index.md': [
          '# Home',
          '',
          '`[code](./nope.md)`',
          '',
          '```md',
          '[fenced](./nope.md)',
          '```',
          '',
          ':::card{title="Card" href="./card.md"}',
          'Body',
          ':::',
        ].join('\n'),
      },
      page: 'index.md',
    })

    expect(result.map((diagnostic) => `${diagnostic.line} ${diagnostic.message}`)).toEqual([
      '9 Link "./card.md" goes to /docs/card, which no page or file of this docs set serves after this sync.',
    ])
  })
})
