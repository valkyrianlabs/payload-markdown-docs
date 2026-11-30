import { describe, expect, it } from 'vitest'

import { docsOutlineMigrationSql } from './docsOutline.js'

describe('docsOutlineMigrationSql', () => {
  // The column `payload migrate:create` generates when an app moves from 1.4 to 1.5 (and its
  // version column when docs drafts are on).
  it('adds the 1.5 outline column to the docs table and, when it exists, its versions table', () => {
    expect(docsOutlineMigrationSql().up).toEqual([
      'ALTER TABLE "docs" ADD COLUMN IF NOT EXISTS "outline" jsonb;',
      'ALTER TABLE IF EXISTS "_docs_v" ADD COLUMN IF NOT EXISTS "version_outline" jsonb;',
    ])
  })

  it('drops it again', () => {
    expect(docsOutlineMigrationSql().down).toEqual([
      'ALTER TABLE "docs" DROP COLUMN IF EXISTS "outline";',
      'ALTER TABLE IF EXISTS "_docs_v" DROP COLUMN IF EXISTS "version_outline";',
    ])
  })

  it('follows a changed docs collection slug', () => {
    const { up } = docsOutlineMigrationSql({ docsCollectionSlug: 'productDocs' })

    expect(up[0]).toContain('"product_docs"')
    expect(up[1]).toContain('"_product_docs_v"')
  })
})
