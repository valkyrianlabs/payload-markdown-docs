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
- `PayloadMarkdownDocsPage`: breadcrumbs and previous / next defer to a host layout's own. Not
  rendered with `renderSidebar={false}` unless asked for by prop; otherwise hidden when the
  layout has its own (`nav` labels, `rel="prev|next"` links or
  `data-payload-markdown-docs-host`). Fixes both showing twice on sites with their own layout.
