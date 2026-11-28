/**
 * Real-Postgres tests for sync diagnostics: payload-markdown renderer findings and link checks
 * stored on sync runs and docs sets, and strict checks from the client and the docs set.
 *
 * Gated on PAYLOAD_MARKDOWN_DOCS_RUN_DB_TESTS=1 (and DATABASE_URL). Endpoint handlers come
 * from the dev config, which imports `../dist`: run `pnpm build` first.
 */
import type { Payload } from 'payload'

import config from '@payload-config'
import { getPayload } from 'payload'
import { afterAll, beforeAll, describe, expect, test, vi } from 'vitest'

import {
  buildManifest,
  callSync,
  createDocsSet,
  createSyncKey,
  findDocsBySource,
  registerSyncKey,
  runDbTests,
  type SyncKey,
  uniqueSlug,
} from './helpers/syncHarness.js'

vi.mock('next/cache', () => ({
  revalidatePath: vi.fn(),
  revalidateTag: vi.fn(),
  unstable_cache: (fn: (...args: unknown[]) => unknown) => fn,
}))

const describeDb = runDbTests ? describe : describe.skip

let payload: Payload
let key: SyncKey

const files = [
  { content: '# Home\n\n:::callout{theme="warning"}\nCareful.\n:::\n\n[Guide](./guide.md#setup)\n', path: 'index.md' },
  { content: '# Guide\n\n## Setup\n', path: 'guide.md' },
]

// eslint-disable-next-line @typescript-eslint/no-explicit-any
const syncRun = async (id: string): Promise<Record<string, any>> =>
  // eslint-disable-next-line @typescript-eslint/no-explicit-any
  (await payload.findByID({ id, collection: 'docs-sync-runs', overrideAccess: true })) as any

// eslint-disable-next-line @typescript-eslint/no-explicit-any
const mainRecord = async (id: number | string): Promise<Record<string, any>> =>
  // eslint-disable-next-line @typescript-eslint/no-explicit-any
  (await payload.findByID({ id, collection: 'docs-sets', draft: false, overrideAccess: true })) as any

describeDb('sync diagnostics (real DB)', () => {
  beforeAll(async () => {
    payload = await getPayload({ config })
    key = createSyncKey()
    await registerSyncKey(payload, key)
  })

  afterAll(async () => {
    await payload?.destroy()
  })

  test('diagnostics are stored on the sync run and summarized on the docs set', async () => {
    const slug = uniqueSlug('diagnostics')
    const set = await createDocsSet(payload, slug)
    const result = await callSync({ key, manifest: buildManifest(slug, files), payload })

    expect(result.status).toBe(200)
    expect(result.json.diagnostics).toMatchObject({
      counts: { error: 0, warning: 1 },
      items: [
        expect.objectContaining({ code: 'unknown-theme', line: 3, path: 'index.md', severity: 'warning', source: 'theme' }),
      ],
      pages: { checked: 2, total: 2, unchecked: 0 },
      passed: true,
    })

    const run = await syncRun(result.json.syncRunId)

    expect(run.diagnostics).toEqual(result.json.diagnostics)
    expect((await mainRecord(set.id)).sync).toMatchObject({
      diagnostics: {
        counts: { error: 0, warning: 1 },
        items: [expect.objectContaining({ code: 'unknown-theme' })],
        scope: 'changed',
        syncRunId: result.json.syncRunId,
        total: 1,
      },
      lastStatus: 'success',
    })

    // Nothing changed: nothing is rendered, and the docs set keeps the new (empty) result.
    const again = await callSync({ key, manifest: buildManifest(slug, files), payload })

    expect(again.json.diagnostics).toMatchObject({ items: [], pages: { checked: 0, total: 2 }, scope: 'changed' })
    expect((await mainRecord(set.id)).sync.diagnostics).toMatchObject({ pages: { checked: 0 }, total: 0 })
  })

  test('the docs set setting "Strict Markdown checks" rejects a sync before anything is written', async () => {
    const slug = uniqueSlug('diagnostics-strict')
    const set = await createDocsSet(payload, slug, { strictChecks: true })
    const runsBefore = (await payload.count({ collection: 'docs-sync-runs', overrideAccess: true })).totalDocs
    const rejected = await callSync({ key, manifest: buildManifest(slug, files), payload })

    expect(rejected.status).toBe(422)
    expect(rejected.json).toMatchObject({
      diagnostics: { passed: false, scope: 'full', strict: true },
      error: { code: 'diagnostics_failed', issues: [expect.objectContaining({ code: 'unknown-theme', path: 'index.md' })] },
    })
    expect(await findDocsBySource(payload, slug)).toEqual([])
    expect((await mainRecord(set.id)).sync?.lastStatus ?? null).toBeNull()
    // Only a failed sync run records why.
    expect((await payload.count({ collection: 'docs-sync-runs', overrideAccess: true })).totalDocs).toBe(runsBefore + 1)
    expect(await syncRun(rejected.json.syncRunId)).toMatchObject({
      diagnostics: { passed: false, strict: true },
      errors: [expect.objectContaining({ message: expect.stringContaining('Strict checks failed') })],
      mode: 'sync',
      sourceId: slug,
      status: 'failed',
    })

    const fixed = files.map((file) => ({ ...file, content: file.content.replace('theme="warning"', 'theme="soft"') }))
    const accepted = await callSync({ key, manifest: buildManifest(slug, fixed), payload })

    expect(accepted.status).toBe(200)
    expect(accepted.json.diagnostics).toMatchObject({ counts: { error: 0, warning: 0 }, passed: true, strict: true })
    expect(await findDocsBySource(payload, slug)).toHaveLength(2)
  })

  test('a strict dry run reports the failure without rejecting', async () => {
    const slug = uniqueSlug('diagnostics-plan')

    await createDocsSet(payload, slug)

    const plan = await callSync({
      key,
      manifest: buildManifest(slug, files, { checks: { strict: true }, mode: 'dry-run' }),
      payload,
    })

    expect(plan.status).toBe(200)
    expect(plan.json.diagnostics).toMatchObject({ passed: false, strict: true })
    expect(await syncRun(plan.json.syncRunId)).toMatchObject({ diagnostics: { passed: false }, status: 'failed' })
  })
})
