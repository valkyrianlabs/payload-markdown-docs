# Agents

This project uses the Payload CMS skill at `.agents/skills/payload/`.
Start with `.agents/skills/payload/SKILL.md` for a quick reference, then see `.agents/skills/payload/reference/` for detailed docs.

## Database schema changes

Whenever a change effectively alters the database schema this plugin gives an app (a collection
field added, removed, renamed or retyped; a new collection; versions or drafts turned on; an index
or relation changed), ship the migration with it, in the same release:

- export the statements from `src/migrations/` (see `docsSyncDiagnostics.ts`) so apps can apply
  them with `payload migrate`, with a test that pins the SQL;
- document the exact tables and columns in `docs/reference/upgrade-<version>.md`, with both the
  `pnpm payload migrate:create` route and the shipped migration;
- put a "Database migration required" line at the top of the staged release notes and changelog.

A change that leaves the schema as it is needs none of this: no empty migrations.

