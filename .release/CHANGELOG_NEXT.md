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
- Fix the page link rewriter: links whose label contains a code span are
  rewritten (code spans are masked while links are matched, not cut out).
- Diagnostics budget per request (sync.diagnostics.budget: maxRenderMs 15000,
  maxPages 500; changed pages first, pages.unchecked and check_budget_exhausted,
  an error under strict), one diagnostics run per process at a time, checks.full
  ignored for GitHub OIDC pull-request tokens unless
  allowFullCheckFromPullRequests; messages capped at 300 characters; the check
  never raises (page_not_rendered, link_check_failed items; render-failed text
  replaced); failed renderer loads cached.
- Strict requests use manifest version 2 (requires checks.strict) so older
  servers refuse them before writing; rejected strict syncs and failing strict
  dry runs are recorded as failed sync runs.
- Link checks accept generated llms files and skill zips, skip other docs sets,
  use every rendered element id, render unrendered targets before reporting an
  anchor, and report a broken reference once; pmdocs prints server text without
  control characters.
