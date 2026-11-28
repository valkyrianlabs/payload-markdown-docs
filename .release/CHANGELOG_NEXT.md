<!--
vl-release staged changelog: package-facing changes for the NEXT release.
Maintained continuously while working; `vlr prepare` renders it into debian/changelog
and resets this file to this template.

Format: one "- " bullet per change (concise, technical). Indent continuation lines.
Optional "## Section" headings group bullets; if used, every bullet must be under one.
One level of nested "  - " detail bullets is allowed. Consolidate; don't paste commit logs.
-->
- Parse numeric frontmatter values with strtod_l in the "C" locale instead of
  floating-point std::from_chars, which the macOS 15 SDK's libc++ lacks.
- Sync endpoint renders created and changed pages with payload-markdown/render
  (docs collection settings plus sync.diagnostics.renderer) and returns the
  renderer's diagnostics plus broken_link/broken_anchor link checks in a new
  diagnostics response object; stored on sync runs (diagnostics JSON column)
  and summarized on docs sets (sync.diagnostics), the DocsSetManager and the
  docsSyncRuns/docsStructure MCP tools.
- Full checks on checks.full, strict checks, or when a sync removes or moves a
  route or a changed page loses a heading id; render failures are reported as
  diagnostics_failed / diagnostics_unavailable errors.
- Strict checks (manifest checks.strict or the docs set's strictChecks field)
  reject applied syncs with diagnostics_failed (422) before any write; dry runs
  report passed: false. sync.diagnostics: false turns the step off.
- Manifest gains the optional checks object (strict, full), validated in
  TypeScript and C++ with contract vectors; contracts/vectors/diagnostics.json
  pins the response object and the CLI line format.
- pmdocs push prints diagnostics as path:line:col severity code message and
  adds diagnostics/diagnosticsFailed to --json; new --strict and --full-check
  flags; pmdocs plan --endpoint runs a signed server dry run.
- PayloadMarkdownDocsPage forwards themes, palettes, code, overrides and
  rendererProps to MarkdownRenderer; /next exports
  rewritePayloadMarkdownDocsLinks and its option types.
- Postgres migration: docs_sync_runs.diagnostics, docs_sets.strict_checks and
  docs_sets.sync_diagnostics (and _docs_sets_v versions).
