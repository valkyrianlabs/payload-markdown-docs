import { describe, expect, it } from 'vitest'

import { docsSyncDiagnosticsMigrationSql } from './docsSyncDiagnostics.js'

describe('docsSyncDiagnosticsMigrationSql', () => {
  // The same five columns `payload migrate:create` generates when an app moves from 1.3 to 1.4.
  it('adds the 1.4 columns to the default tables, idempotently', () => {
    expect(docsSyncDiagnosticsMigrationSql().up).toEqual([
      'ALTER TABLE "docs_sets" ADD COLUMN IF NOT EXISTS "strict_checks" boolean DEFAULT false;',
      'ALTER TABLE "docs_sets" ADD COLUMN IF NOT EXISTS "sync_diagnostics" jsonb;',
      'ALTER TABLE "_docs_sets_v" ADD COLUMN IF NOT EXISTS "version_strict_checks" boolean DEFAULT false;',
      'ALTER TABLE "_docs_sets_v" ADD COLUMN IF NOT EXISTS "version_sync_diagnostics" jsonb;',
      'ALTER TABLE "docs_sync_runs" ADD COLUMN IF NOT EXISTS "diagnostics" jsonb;',
    ])
  })

  it('drops them again', () => {
    expect(docsSyncDiagnosticsMigrationSql().down).toEqual([
      'ALTER TABLE "docs_sets" DROP COLUMN IF EXISTS "strict_checks";',
      'ALTER TABLE "docs_sets" DROP COLUMN IF EXISTS "sync_diagnostics";',
      'ALTER TABLE "_docs_sets_v" DROP COLUMN IF EXISTS "version_strict_checks";',
      'ALTER TABLE "_docs_sets_v" DROP COLUMN IF EXISTS "version_sync_diagnostics";',
      'ALTER TABLE "docs_sync_runs" DROP COLUMN IF EXISTS "diagnostics";',
    ])
  })

  it('follows changed collection slugs', () => {
    const { up } = docsSyncDiagnosticsMigrationSql({
      docsSetsCollectionSlug: 'productDocs-sets',
      syncRunsCollectionSlug: 'sync-history',
    })

    expect(up[0]).toContain('"product_docs_sets"')
    expect(up[2]).toContain('"_product_docs_sets_v"')
    expect(up[4]).toContain('"sync_history"')
  })
})
