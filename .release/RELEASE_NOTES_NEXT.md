<!--
vl-release staged release notes: the user-facing story of the NEXT release.
Maintained continuously while working; `vlr prepare` promotes it into the release notes
history (and the GitHub release) and resets this file to this template.

Format: the first line is "# <release title>" WITHOUT a version number (vlr adds it).
Everything after the title is the Markdown release body. Describe the resulting behavior
for users and operators; keep it representative of what actually ships.

Parallel changes: add a file per change to .release/notes.d/ (and .release/changelog.d/)
instead of editing this file; `vlr prepare` appends them below this body. The title here
is still required; the body may then be empty.
-->
# The 1.4 database migration, shipped with the package

**Upgrading from 1.3: one database migration is required.** 1.4.0 added five columns (sync
diagnostics and the "Strict Markdown checks" setting). An app updated without them fails to build
or start with `column docs_sets.strict_checks does not exist`.

`pnpm payload migrate:create` generates the migration as before. The package now also ships the
statements, as `docsSyncDiagnosticsMigrationSql()` in `payload-markdown-docs/migrations`, for a
hand-written migration that a deploy running `payload migrate` applies. Every statement uses
`IF NOT EXISTS`. See [Upgrading to 1.4](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/reference/upgrade-1-4).

