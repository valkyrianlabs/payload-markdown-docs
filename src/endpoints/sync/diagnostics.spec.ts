import { beforeEach, describe, expect, it, vi } from 'vitest'

import type { SyncContext } from './context.js'
import type { SyncPlan } from './plan.js'

import {
  buildSyncDiagnosticsReport,
  countFrontmatterLines,
  formatSyncDiagnostic,
  summarizeSyncDiagnostics,
} from '../../sync/diagnostics.js'
import { planDocsSync, validateDocsManifest } from '../../sync/index.js'

const renderer = vi.hoisted(() => ({
  extractHeadingAnchors: vi.fn((): Array<{ depth: number; id: string; text: string }> => []),
  failLoad: false,
  renderMarkdown: vi.fn(),
}))

vi.mock('./renderer.js', () => ({
  loadPayloadMarkdownRender: () =>
    Promise.resolve(
      renderer.failLoad
        ? { error: new Error('Cannot find package payload-markdown'), firstFailure: true, ok: false }
        : {
            module: { extractHeadingAnchors: renderer.extractHeadingAnchors, renderMarkdown: renderer.renderMarkdown },
            ok: true,
          },
    ),
}))

const { checkSyncDiagnostics } = await import('./diagnostics.js')

const logger = { error: vi.fn() }

const contextFor = (
  files: Record<string, string>,
  checks?: Record<string, boolean>,
  extra: { diagnostics?: Record<string, unknown>; identity?: Record<string, unknown> } = {},
) => {
  const validation = validateDocsManifest(
    {
      ...(checks ? { checks } : {}),
      files: Object.entries(files).map(([path, content]) => ({ content, path })),
      source: { id: 'main-docs' },
      version: 1,
    },
    { routeBase: '/docs' },
  )

  if (!validation.ok) {
    throw new Error(JSON.stringify(validation.issues))
  }

  const context = {
    identity: extra.identity ?? { keyId: 'k' },
    manifest: validation.data,
    options: { diagnostics: extra.diagnostics, docsCollectionSlug: 'docs' },
    policy: { apply: false, deleteBehavior: 'archive' },
    req: { payload: { logger } },
    source: {
      docsSet: { id: 1, slug: 'main-docs', productRoute: '/docs', routeBase: '/docs', routeMode: 'docs-root' },
    },
  } as unknown as SyncContext
  const syncPlan = {
    assetPlan: { archive: [], create: [], delete: [], unchanged: [], update: [] },
    existingAssets: [],
    existingDocs: [],
    plan: planDocsSync({ desired: validation.data, existing: [] }),
  } as unknown as SyncPlan

  return { context, syncPlan }
}

const clean = (overrides: Record<string, unknown> = {}) => ({
  diagnostics: [],
  errors: [],
  headings: [],
  html: '',
  links: [],
  ...overrides,
})

beforeEach(() => {
  renderer.failLoad = false
  renderer.renderMarkdown.mockReset()
  renderer.extractHeadingAnchors.mockReset()
  renderer.extractHeadingAnchors.mockImplementation(() => [])
  logger.error.mockReset()
})

describe('sync diagnostics stage', () => {
  it('reports a page the renderer cannot render, and still checks the others', async () => {
    renderer.renderMarkdown.mockImplementation((markdown: string) =>
      markdown.includes('boom')
        ? Promise.reject(new Error('renderer exploded'))
        : Promise.resolve(
            clean({
              diagnostics: [{ code: 'unknown-theme', column: 1, line: 2, message: 'Unknown theme.', severity: 'warning', source: 'theme' }],
            }),
          ),
    )

    const { context, syncPlan } = contextFor({ 'a.md': '---\ntitle: A\n---\n# A\n:::x\n', 'b.md': '# B\n\nboom\n' })
    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report).toMatchObject({ pages: { checked: 2, total: 2, unchecked: 0 }, passed: true, status: 'checked' })
    expect(report.items).toEqual([
      { code: 'unknown-theme', column: 1, line: 5, message: 'Unknown theme.', path: 'a.md', severity: 'warning', source: 'theme' },
      {
        code: 'page_not_rendered',
        message: 'payload-markdown could not render this page for the sync checks. See the server log.',
        path: 'b.md',
        severity: 'error',
        source: 'sync',
      },
    ])
    // The cause is logged, never sent to the client (DOCS-17).
    expect(logger.error).toHaveBeenCalledWith(expect.objectContaining({ msg: 'Docs sync diagnostics could not render b.md.' }))
    expect(JSON.stringify(report)).not.toContain('renderer exploded')
    // Renderer config: the docs collection's field scope, settings from the Payload instance.
    expect(renderer.renderMarkdown).toHaveBeenCalledWith(
      '# A\n:::x\n',
      expect.objectContaining({ collectionSlug: 'docs', scope: 'field', settings: context.req.payload }),
    )
  })

  it("replaces payload-markdown's raw render-failed text with a generic message", async () => {
    renderer.renderMarkdown.mockResolvedValue(
      clean({
        diagnostics: [{ code: 'render-failed', message: "ENOENT: /srv/app/secret/path.js", severity: 'error', source: 'render' }],
        errors: ['ENOENT: /srv/app/secret/path.js'],
      }),
    )

    const { context, syncPlan } = contextFor({ 'a.md': '# A\n' })
    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report.items).toEqual([
      expect.objectContaining({ code: 'render-failed', message: 'payload-markdown could not render this page. See the server log.' }),
    ])
    expect(JSON.stringify(report)).not.toContain('/srv/app')
    expect(logger.error).toHaveBeenCalled()
  })

  it('reports a renderer that cannot be loaded as an error, failing strict checks', async () => {
    renderer.failLoad = true

    const { context, syncPlan } = contextFor({ 'a.md': '# A\n' }, { strict: true })
    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report).toMatchObject({
      counts: { error: 1 },
      items: [expect.objectContaining({ code: 'diagnostics_unavailable', severity: 'error', source: 'sync' })],
      pages: { checked: 0, total: 1 },
      passed: false,
      scope: 'full',
      status: 'failed',
      strict: true,
    })
  })

  it('contains failures of the link phase: a page whose links cannot be checked is an error item', async () => {
    renderer.renderMarkdown.mockImplementation((markdown: string) =>
      Promise.resolve(clean({ links: markdown.includes('B') ? [{ kind: 'link', url: '/docs/a#x' }] : [] })),
    )
    renderer.extractHeadingAnchors.mockImplementation(() => {
      throw new Error('extractor exploded')
    })

    const { context, syncPlan } = contextFor({ 'a.md': '# A\n', 'b.md': '# B\n' })
    // a.md is rendered too, so the anchor lookup uses its rendered ids; make it unrendered.
    syncPlan.plan.create = syncPlan.plan.create.filter((change) => change.sourcePath === 'b.md')
    syncPlan.plan.unchanged = []

    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report.status).toBe('checked')
    expect(report.items).toContainEqual(
      expect.objectContaining({ code: 'link_check_failed', path: 'b.md', severity: 'error', source: 'sync' }),
    )
  })

  it('renders an unrendered target page before reporting a broken anchor (ids that are not headings)', async () => {
    renderer.renderMarkdown.mockImplementation((markdown: string) =>
      Promise.resolve(
        markdown.includes('Target')
          ? clean({ html: '<h1 id="target">Target</h1><div id="user-content-raw" role="tabpanel"></div>' })
          : clean({ links: [{ kind: 'link', url: '/docs/target#user-content-raw' }, { kind: 'link', url: '/docs/target#nope' }] }),
      ),
    )

    const { context, syncPlan } = contextFor({ 'index.md': '# Home\n', 'target.md': '# Target\n' })
    syncPlan.plan.create = syncPlan.plan.create.filter((change) => change.sourcePath === 'index.md')

    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report.pages).toEqual({ checked: 1, total: 2, unchecked: 0 })
    expect(report.items.map((item) => item.message)).toEqual([
      'Link "/docs/target#nope" goes to #nope on /docs/target, but that page has no element with that id.',
    ])
    expect(renderer.renderMarkdown).toHaveBeenCalledTimes(2)
  })

  it('stops at the render budget, changed pages first; under strict that fails', async () => {
    renderer.renderMarkdown.mockResolvedValue(clean())
    const files = { 'a.md': '# A\n', 'b.md': '# B\n', 'c.md': '# C\n', 'd.md': '# D\n' }
    const { context, syncPlan } = contextFor(files, { strict: true }, { diagnostics: { budget: { maxPages: 2 } } })

    // c.md changed; the others are unchanged.
    syncPlan.plan.create = syncPlan.plan.create.filter((change) => change.sourcePath === 'c.md')

    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(renderer.renderMarkdown.mock.calls[0][0]).toBe('# C\n')
    expect(report).toMatchObject({ pages: { checked: 2, total: 4, unchecked: 2 }, passed: false, scope: 'full' })
    expect(report.items).toEqual([
      expect.objectContaining({
        code: 'check_budget_exhausted',
        message: expect.stringContaining('2 of 4 pages were not checked. Strict checks need every page checked.'),
        severity: 'error',
      }),
    ])

    const relaxed = contextFor(files, undefined, { diagnostics: { budget: { maxRenderMs: 0 } } })
    const none = await checkSyncDiagnostics(relaxed.context, relaxed.syncPlan)

    expect(none).toMatchObject({ pages: { checked: 0, total: 4, unchecked: 4 }, passed: true })
    expect(none.items).toEqual([expect.objectContaining({ code: 'check_budget_exhausted', severity: 'info' })])
  })

  it('runs one diagnostics stage at a time and queues the rest', async () => {
    let active = 0
    let peak = 0

    renderer.renderMarkdown.mockImplementation(async () => {
      active++
      peak = Math.max(peak, active)
      await new Promise((resolve) => setTimeout(resolve, 5))
      active--

      return clean()
    })

    const runs = Array.from({ length: 4 }, (_, index) =>
      contextFor({ [`p${index}-a.md`]: '# A\n', [`p${index}-b.md`]: '# B\n' }),
    )
    const reports = await Promise.all(runs.map(({ context, syncPlan }) => checkSyncDiagnostics(context, syncPlan)))

    expect(peak).toBe(1)
    expect(reports.every((report) => report.pages.checked === 2)).toBe(true)
  })

  it('ignores --full-check from pull-request tokens unless the server allows it', async () => {
    renderer.renderMarkdown.mockResolvedValue(clean())
    const files = { 'a.md': '# A\n', 'b.md': '# B\n' }
    const pullRequest = { keyId: 'oidc', oidcClaims: { event_name: 'pull_request', ref: 'refs/pull/7/merge' } }
    const ignoring = contextFor(files, { full: true }, { identity: pullRequest })

    ignoring.syncPlan.plan.create = ignoring.syncPlan.plan.create.filter((change) => change.sourcePath === 'a.md')

    const ignored = await checkSyncDiagnostics(ignoring.context, ignoring.syncPlan)

    expect(ignored).toMatchObject({ ignored: ['checks.full'], pages: { checked: 1, total: 2 }, scope: 'changed' })
    expect(ignored.items).toEqual([expect.objectContaining({ code: 'full_check_ignored', severity: 'info' })])

    const allowing = contextFor(files, { full: true }, {
      diagnostics: { allowFullCheckFromPullRequests: true },
      identity: pullRequest,
    })

    allowing.syncPlan.plan.create = allowing.syncPlan.plan.create.filter((change) => change.sourcePath === 'a.md')
    expect(await checkSyncDiagnostics(allowing.context, allowing.syncPlan)).toMatchObject({
      pages: { checked: 2 },
      scope: 'full',
    })

    // Strict from a pull request still checks every page (under the budget).
    const strict = contextFor(files, { full: true, strict: true }, { identity: pullRequest })

    expect(await checkSyncDiagnostics(strict.context, strict.syncPlan)).toMatchObject({
      ignored: ['checks.full'],
      pages: { checked: 2 },
      scope: 'full',
    })
  })
})

describe('sync diagnostics report', () => {
  const item = (path: string | undefined, line?: number, column?: number, severity: 'error' | 'info' | 'warning' = 'warning') => ({
    column,
    line,
    message: `${path}:${line}:${column}`,
    path,
    severity,
    source: 'theme',
  })

  it('sorts by path, line and column, counts everything and truncates items', () => {
    const report = buildSyncDiagnosticsReport({
      diagnostics: [
        item('b.md', 3, 1),
        item('a.md', 10, 2, 'info'),
        item('a.md', 2, 9, 'error'),
        item(undefined),
        item('a.md', 2, 1),
        item('a.md'),
      ],
      maxItems: 4,
      pages: { checked: 2, total: 5 },
      scope: 'changed',
      status: 'checked',
      strict: false,
    })

    expect(report.items.map((entry) => entry.message)).toEqual([
      'undefined:undefined:undefined',
      'a.md:undefined:undefined',
      'a.md:2:1',
      'a.md:2:9',
    ])
    expect(report).toMatchObject({ counts: { error: 1, info: 1, warning: 4 }, omitted: 2, passed: true })
    // Undefined positions are left out of the wire object.
    expect(Object.keys(report.items[0])).toEqual(['message', 'severity', 'source'])
  })

  it('fails strict checks on warnings and errors, never on info', () => {
    const build = (severity: 'error' | 'info' | 'warning') =>
      buildSyncDiagnosticsReport({
        diagnostics: [item('a.md', 1, 1, severity)],
        pages: { checked: 1, total: 1 },
        scope: 'full',
        status: 'checked',
        strict: true,
      }).passed

    expect([build('info'), build('warning'), build('error')]).toEqual([true, false, false])
  })

  it('summarizes for the docs set with a short item preview', () => {
    const report = buildSyncDiagnosticsReport({
      diagnostics: Array.from({ length: 30 }, (_, index) => item('a.md', index + 1, 1)),
      pages: { checked: 1, total: 1 },
      scope: 'full',
      status: 'checked',
      strict: false,
    })
    const summary = summarizeSyncDiagnostics({ checkedAt: new Date('2026-01-01T00:00:00Z'), report, syncRunId: 7 })

    expect(summary).toMatchObject({ checkedAt: '2026-01-01T00:00:00.000Z', syncRunId: '7', total: 30 })
    expect(summary.items).toHaveLength(20)
  })

  it('counts frontmatter lines so renderer lines map to file lines', () => {
    expect(countFrontmatterLines('# A\n', '# A\n')).toBe(0)
    expect(countFrontmatterLines('﻿# A\n', '# A\n')).toBe(0)
    expect(countFrontmatterLines('---\ntitle: A\n---\n# A\n', '# A\n')).toBe(3)
    // The blank line after the closing delimiter is dropped from the body.
    expect(countFrontmatterLines('---\r\ntitle: A\r\n---\r\n\r\n# A\r\n', '# A\n')).toBe(4)
  })

  it('formats one line per finding as path:line:col severity code message', () => {
    expect(
      formatSyncDiagnostic({ code: 'unknown-theme', column: 1, line: 7, message: 'Unknown theme.', path: 'a.md', severity: 'warning', source: 'theme' }),
    ).toBe('a.md:7:1 warning unknown-theme Unknown theme.')
    expect(formatSyncDiagnostic({ line: 3, message: 'M', path: 'a.md', severity: 'info', source: 'code' })).toBe('a.md:3 info code M')
    expect(formatSyncDiagnostic({ code: 'diagnostics_unavailable', message: 'M', severity: 'error', source: 'sync' })).toBe(
      '(docs set) error diagnostics_unavailable M',
    )
  })
})
