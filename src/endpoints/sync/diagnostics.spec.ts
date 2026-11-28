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
  failLoad: false,
  renderMarkdown: vi.fn(),
}))

vi.mock('./renderer.js', () => ({
  loadPayloadMarkdownRender: () =>
    renderer.failLoad
      ? Promise.reject(new Error('Cannot find package payload-markdown'))
      : Promise.resolve({
          extractHeadingAnchors: () => [],
          renderMarkdown: renderer.renderMarkdown,
        }),
}))

const { checkSyncDiagnostics } = await import('./diagnostics.js')

const logger = { error: vi.fn() }

const contextFor = (files: Record<string, string>, checks?: Record<string, boolean>) => {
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
    manifest: validation.data,
    options: { docsCollectionSlug: 'docs' },
    policy: { apply: false, deleteBehavior: 'archive' },
    req: { payload: { logger } },
    source: {
      docsSet: { id: 1, slug: 'main-docs', productRoute: '/docs', routeBase: '/docs', routeMode: 'docs-root' },
    },
  } as unknown as SyncContext
  const syncPlan = {
    existingAssets: [],
    existingDocs: [],
    plan: planDocsSync({ desired: validation.data, existing: [] }),
  } as unknown as SyncPlan

  return { context, syncPlan }
}

beforeEach(() => {
  renderer.failLoad = false
  renderer.renderMarkdown.mockReset()
  logger.error.mockReset()
})

describe('sync diagnostics stage', () => {
  it('reports a page the renderer cannot render, and still checks the others', async () => {
    renderer.renderMarkdown.mockImplementation((markdown: string) =>
      markdown.includes('boom')
        ? Promise.reject(new Error('renderer exploded'))
        : Promise.resolve({
            diagnostics: [{ code: 'unknown-theme', column: 1, line: 2, message: 'Unknown theme.', severity: 'warning', source: 'theme' }],
            errors: [],
            headings: [],
            links: [],
          }),
    )

    const { context, syncPlan } = contextFor({ 'a.md': '---\ntitle: A\n---\n# A\n:::x\n', 'b.md': '# B\n\nboom\n' })
    const report = await checkSyncDiagnostics(context, syncPlan)

    expect(report).toMatchObject({ pages: { checked: 2, total: 2 }, passed: true, status: 'checked' })
    expect(report.items).toEqual([
      { code: 'unknown-theme', column: 1, line: 5, message: 'Unknown theme.', path: 'a.md', severity: 'warning', source: 'theme' },
      {
        code: 'diagnostics_failed',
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
