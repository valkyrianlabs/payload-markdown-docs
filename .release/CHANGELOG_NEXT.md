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
- New `pmdocs facts` command (`ls`, `show`, `scaffold`, `fill`, `check`, `unused`, `export`):
  reference tables bound to facts extracted from the code through `docs/facts.toml`.
- Database migration required when upgrading from 1.3 (five additive columns, added in 1.4.0).
  The statements now ship as `docsSyncDiagnosticsMigrationSql()` in the `/migrations` export.

