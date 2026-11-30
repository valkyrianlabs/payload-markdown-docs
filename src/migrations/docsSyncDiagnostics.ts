import {
  DEFAULT_DOCS_SETS_COLLECTION_SLUG,
  DEFAULT_DOCS_SYNC_RUNS_COLLECTION_SLUG,
} from '../constants.js'

export type DocsSyncDiagnosticsMigrationOptions = {
  /** The docs sets collection slug, when it was changed with `collections.docsSets.slug`. */
  docsSetsCollectionSlug?: string
  /** The sync runs collection slug, when it was changed with `collections.syncRuns.slug`. */
  syncRunsCollectionSlug?: string
}

export type DocsSyncDiagnosticsMigrationSql = {
  /** Statements that remove the 1.4 columns again. */
  down: string[]
  /** Statements that add the 1.4 columns. Safe to run more than once. */
  up: string[]
}

/** The table name Payload's SQL adapters derive from a collection slug. */
export function toTableName(slug: string): string {
  return slug
    .replace(/([a-z0-9])([A-Z])/g, '$1_$2')
    .replace(/[^A-Z0-9]+/gi, '_')
    .replace(/^_+|_+$/g, '')
    .toLowerCase()
}

/**
 * The Postgres statements for the columns 1.4 added (sync diagnostics and the
 * "Strict Markdown checks" setting). `pnpm payload migrate:create` generates
 * the same columns from your config and is the usual way to get them; use this
 * when you write migrations by hand, or to apply the change in a deploy that
 * only runs `payload migrate`:
 *
 * ```ts
 * import { type MigrateDownArgs, type MigrateUpArgs, sql } from '@payloadcms/db-postgres'
 * import { docsSyncDiagnosticsMigrationSql } from 'payload-markdown-docs/migrations'
 *
 * const statements = docsSyncDiagnosticsMigrationSql()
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
 * Every `up` statement uses `IF NOT EXISTS`, so it is a no-op where the
 * columns already exist. MongoDB needs no migration.
 */
export function docsSyncDiagnosticsMigrationSql({
  docsSetsCollectionSlug = DEFAULT_DOCS_SETS_COLLECTION_SLUG,
  syncRunsCollectionSlug = DEFAULT_DOCS_SYNC_RUNS_COLLECTION_SLUG,
}: DocsSyncDiagnosticsMigrationOptions = {}): DocsSyncDiagnosticsMigrationSql {
  const docsSets = toTableName(docsSetsCollectionSlug)
  const docsSetsVersions = `_${docsSets}_v`
  const syncRuns = toTableName(syncRunsCollectionSlug)

  const columns: Array<[table: string, column: string, type: string]> = [
    [docsSets, 'strict_checks', 'boolean DEFAULT false'],
    [docsSets, 'sync_diagnostics', 'jsonb'],
    [docsSetsVersions, 'version_strict_checks', 'boolean DEFAULT false'],
    [docsSetsVersions, 'version_sync_diagnostics', 'jsonb'],
    [syncRuns, 'diagnostics', 'jsonb'],
  ]

  return {
    down: columns.map(([table, column]) => `ALTER TABLE "${table}" DROP COLUMN IF EXISTS "${column}";`),
    up: columns.map(
      ([table, column, type]) => `ALTER TABLE "${table}" ADD COLUMN IF NOT EXISTS "${column}" ${type};`,
    ),
  }
}
