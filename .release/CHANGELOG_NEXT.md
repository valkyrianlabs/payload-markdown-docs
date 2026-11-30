<!--
vl-release staged changelog: package-facing changes for the NEXT release.
Maintained continuously while working; `vlr prepare` renders it into debian/changelog
and resets this file to this template.

Format: one "- " bullet per change (concise, technical). Indent continuation lines.
Optional "## Section" headings group bullets; if used, every bullet must be under one.
One level of nested "  - " detail bullets is allowed. Consolidate; don't paste commit logs.

Parallel changes: add a file per change to .release/changelog.d/ (same format) instead of
editing this file; `vlr prepare` merges them in.
-->
- Database migration required when upgrading from 1.4: new JSON column `outline` on the docs
  collection (`version_outline` on its versions table with drafts), shipped as
  `docsOutlineMigrationSql()` in the `/migrations` export.
- Page outlines (headings and reference entries) stored at sync for every page the checks render;
  unchanged pages get theirs written without a new version.
- Cross-page `:ref`: resolved across the docs set and other docs sets at sync and on docs pages;
  an unresolved one is reported as `unresolved-ref` and fails strict syncs.
- `:::index{scope="set"}` lists the entries of the whole docs set.
- Reference page chrome on `PayloadMarkdownDocsPage`: breadcrumbs, previous / next, "On this
  page" rail; new `/next` helpers and components for custom layouts.
- `llms-full.txt` resolves `:ref`, expands `:::index` and adds a reference index.
- MCP `docsFind` takes `symbol` to look up reference entries.
- Development dependency payload-markdown 1.9.2 (peer range unchanged).
- New `pmdocs facts` command (`ls`, `show`, `scaffold`, `fill`, `check`, `unused`, `export`):
  reference tables bound to facts extracted from the code through `docs/facts.toml`.
- Database migration required when upgrading from 1.3 (five additive columns, added in 1.4.0).
  The statements now ship as `docsSyncDiagnosticsMigrationSql()` in the `/migrations` export.

