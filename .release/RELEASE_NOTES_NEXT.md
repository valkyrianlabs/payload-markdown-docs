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
# Source-backed reference tables with `pmdocs facts`

`pmdocs facts` keeps hand-written reference tables in step with the code. You write the table where
it belongs in your docs; a binding ties its rows to **facts** that your own extractor (or a simple
`@fact` source comment) reports from the code. The CLI fills blank cells and reports cells that
contradict the source. The values stay in the Markdown, so pages need nothing at render time.

- `docs/facts.toml` lists the sources: a `run` command that prints one JSON fact per line, or a
  `scan` of files for `@fact <id> key=value` markers.
- `pmdocs facts ls | show | scaffold | fill | check | unused | export`.
- `pmdocs facts check` extracts afresh every time and exits `1` on drift, so it works as a CI gate.
  A source that fails exits `3` and nothing is reported or written.
- A field the source does not have is the author's to write; an explicit `null`, `false`, `0` or
  `""` is checked like any other value.
- Bindings are optional: `docs-table` rows (`from`, a `fact` column, `fact="…"`, or `-` for a row
  that is deliberately unbound) and inline `:fact[value]{id="…"}` values. Inline values need
  payload-markdown 1.9.2 to render.

See [Source-Backed Reference Tables](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/workflow/facts).
No plugin, collection or database change comes with it.

## The 1.4 database migration, shipped with the package

**Upgrading from 1.3: one database migration is required.** 1.4.0 added five columns (sync
diagnostics and the "Strict Markdown checks" setting). An app updated without them fails to build
or start with `column docs_sets.strict_checks does not exist`.

`pnpm payload migrate:create` generates the migration as before. The package now also ships the
statements, as `docsSyncDiagnosticsMigrationSql()` in `payload-markdown-docs/migrations`, for a
hand-written migration that a deploy running `payload migrate` applies. Every statement uses
`IF NOT EXISTS`. See [Upgrading to 1.4](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/reference/upgrade-1-4).

