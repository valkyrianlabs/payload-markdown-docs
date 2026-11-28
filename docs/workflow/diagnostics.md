---
title: Markdown Diagnostics
navTitle: Diagnostics
description: What the server checks at sync time, how to read the report, strict checks, and full checks.
order: 305
status: published
tags:
  - workflow
  - sync
  - cli
---

# Markdown Diagnostics

`pmdocs validate` checks the docs package (paths, frontmatter, limits) but cannot tell whether a
page renders the way you meant: the native CLI has no Markdown renderer. The sync endpoint does.
Every dry run and sync renders pages with payload-markdown, the renderer the docs pages use, and
reports what it finds next to the plan.

:::toc {title="On this page" depth="2" theme="compact"}
:::

## What is checked

- **Renderer findings.** Whatever payload-markdown reports for the page: an unknown `theme` on a
  directive (`unknown-theme`), an unclosed or stray directive, a directive marker inside a list
  item, a code block language that is not loaded, and so on. These come from payload-markdown
  unchanged (its `source` and `code`); pmdocs does not validate directives itself, so the checks
  always match the renderer version the site runs.
- **Links** (`broken_link`). Each link is resolved exactly as the docs page serves it, after the
  page's link rewriting (relative `./` and `../` links, `index.md`, absolute links under the docs
  set), and must reach a page or file the docs set serves after this sync. A link written to
  `api-reference.md` breaks when that page has `slug: api`: its route is `/<set>/reference/api`.
- **Anchors** (`broken_anchor`). A `#fragment` must match a heading id on the target page (the
  ids the renderer gives headings, duplicates numbered `-1`, `-2`).

External URLs (`https:`, `mailto:`, `//host`) and images are not checked.

The pages are rendered with the payload-markdown settings of the docs collection: plugin defaults
and collection settings from `payloadMarkdown()`, and admin-managed palettes. If your docs page
passes extra renderer options to `PayloadMarkdownDocsPage` (themes, palettes, code options), pass
the same object to `sync.diagnostics.renderer` so the checks see what readers see
([Sync config](/configuration/sync-config)).

## Reading the report

```bash
pmdocs plan ./docs --source main-docs \
  --endpoint "$DOCS_SYNC_ENDPOINT" --key-id local-docs --private-key-env DOCS_SYNC_PRIVATE_KEY
```

`pmdocs plan --endpoint` asks the server for a dry-run plan (the same signed request as
`pmdocs push --dry-run`). `pmdocs push` prints the same section after its summary:

```text
Diagnostics: 2 warnings, 1 info (changed pages, 3 of 75 pages checked)

guide/install.md:12:1 warning unknown-theme Unknown theme "warning" on "callout". Falling back to "soft".
guide/install.md:40:18 warning broken_anchor Link "#setp" goes to #setp, but this page has no heading with that id.

reference/api.md:88:1 info code Code block language "nginx" is not loaded, so it is rendered as plain text. Add it to code.langs to highlight it.
```

One line per finding, grouped by file: `path:line:col severity code message`. Lines count from
the top of the file, frontmatter included. `--json` adds the server's report as `diagnostics`
(counts, the pages checked, the scope, the strict verdict and every item) and
`diagnosticsFailed`.

Findings never block a sync on their own. The same report is stored on the sync run, the docs set
keeps the counts and the first few items (the **Generated Docs** panel shows them), and the
`docsSyncRuns` MCP tool returns them.

## Which pages are checked

A sync checks the pages it creates or changes (the **changed pages** scope). It checks every page
(a **full check**) when:

- you pass `--full-check`, for example after upgrading payload-markdown or changing themes;
- strict checks apply, because a strict verdict covers the whole docs set;
- the sync can break links in pages it does not change: a page is removed or its route moves, or
  a changed page loses a heading id that other pages may link to.

Rendering is quick (about two seconds for a 75-page docs set on an idle machine), so a full check is cheap.

## Strict checks

```bash
pmdocs push ./docs --source main-docs --endpoint "$DOCS_SYNC_ENDPOINT" \
  --key-id local-docs --private-key-env DOCS_SYNC_PRIVATE_KEY --strict
```

With strict checks, any warning or error (renderer findings, broken links and anchors) fails:

- `pmdocs push --strict`: the server rejects the sync with `diagnostics_failed` before anything
  is written, and `pmdocs` prints the findings and exits 1.
- `pmdocs plan --endpoint ... --strict` (or `push --dry-run --strict`): the plan is shown and
  `pmdocs` exits 1.
- Info findings (such as a code language that is not loaded) never fail.

To make every sync of a docs set strict, whichever client sends it, turn on **Strict Markdown
checks** on the docs set (**Sync** tab). Older `pmdocs` versions then get the rejection with the
findings listed as issues.

:::callout {variant="warning" title="Strict checks need a server that checks"}
Servers before payload-markdown-docs 1.4 ignore `--strict`. Against such a server `pmdocs`
reports `diagnostics_unavailable` and exits 1; a `push` has already been applied by then. Run
`pmdocs plan --endpoint ... --strict` first in CI, which fails without writing anything.
:::

## When the check itself fails

A page payload-markdown cannot render is reported as `diagnostics_failed` (an error, so it fails
strict checks) and the cause is logged on the server. If `payload-markdown/render` cannot be
loaded at all, the report has a `diagnostics_unavailable` error and no page is checked. Turning
diagnostics off (`sync.diagnostics: false`) reports `Diagnostics: turned off on the server`, and
strict syncs are then rejected.
