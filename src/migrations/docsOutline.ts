import { DEFAULT_DOCS_COLLECTION_SLUG } from '../constants.js'
import { toTableName } from './docsSyncDiagnostics.js'

export type DocsOutlineMigrationOptions = {
  /** The docs collection slug, when it was changed with `collections.docs.slug`. */
  docsCollectionSlug?: string
}

export type DocsOutlineMigrationSql = {
  /** Statements that remove the 1.5 columns again. */
  down: string[]
  /** Statements that add the 1.5 columns. Safe to run more than once. */
  up: string[]
}

/**
 * The Postgres statements for the column 1.5 added: `outline` on the docs collection (the
 * headings and reference entries the sync records for each page, used by cross-page `:ref`,
 * set indexes, the page rail, `llms-full.txt` and `docsFind`). `pnpm payload migrate:create`
 * generates the same column from your config and is the usual way to get it; use this when you
 * write migrations by hand, or to apply the change in a deploy that only runs `payload migrate`:
 *
 * ```ts
 * import { type MigrateDownArgs, type MigrateUpArgs, sql } from '@payloadcms/db-postgres'
 * import { docsOutlineMigrationSql } from 'payload-markdown-docs/migrations'
 *
 * const statements = docsOutlineMigrationSql()
 *
 * export async function up({ db }: MigrateUpArgs): Promise<void> {
 *   for (const statement of statements.up) await db.execute(sql.raw(statement))
 * }
 *
 * export async function down({ db }: MigrateDownArgs): Promise<void> {
 *   for (const statement of statements.down) await db.execute(sql.raw(statement))
 * }
 * ```
 *
 * The versions table (`_docs_v`) exists only when docs drafts are on (`target.enableDrafts`);
 * its statements use `ALTER TABLE IF EXISTS`, so the same migration fits both. Every `up`
 * statement is a no-op where the column already exists. MongoDB needs no migration.
 */
export function docsOutlineMigrationSql({
  docsCollectionSlug = DEFAULT_DOCS_COLLECTION_SLUG,
}: DocsOutlineMigrationOptions = {}): DocsOutlineMigrationSql {
  const docs = toTableName(docsCollectionSlug)
  const docsVersions = `_${docs}_v`

  return {
    down: [
      `ALTER TABLE "${docs}" DROP COLUMN IF EXISTS "outline";`,
      `ALTER TABLE IF EXISTS "${docsVersions}" DROP COLUMN IF EXISTS "version_outline";`,
    ],
    up: [
      `ALTER TABLE "${docs}" ADD COLUMN IF NOT EXISTS "outline" jsonb;`,
      `ALTER TABLE IF EXISTS "${docsVersions}" ADD COLUMN IF NOT EXISTS "version_outline" jsonb;`,
    ],
  }
}
