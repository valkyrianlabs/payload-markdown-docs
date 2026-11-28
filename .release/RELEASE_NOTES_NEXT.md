<!--
vl-release staged release notes: the user-facing story of the NEXT release.
Maintained continuously while working; `vlr prepare` promotes it into the release notes
history (and the GitHub release) and resets this file to this template.

Format: the first line is "# <release title>" WITHOUT a version number (vlr adds it).
Everything after the title is the Markdown release body. Describe the resulting behavior
for users and operators; keep it representative of what actually ships.
-->
# Markdown diagnostics and link checks at sync; Homebrew on macOS 15

## Markdown diagnostics at sync

Docs that sync cleanly can still render wrong. A callout written `theme="warning"` (a variant
name, not a theme) renders as a plain note, a directive left open swallows the rest of the page,
and a link to a renamed page 404s. Nothing reported any of it. Now every dry run and sync renders
the pages it creates or changes with payload-markdown, the renderer your docs pages use, and
reports what it finds:

```text
Diagnostics: 3 warnings, 1 info (changed pages, 4 of 75 pages checked)

guide/install.md:12:1 warning unknown-theme Unknown theme "warning" on "callout". Falling back to "soft".
guide/install.md:40:18 warning broken_anchor Link "#setp" goes to #setp, but this page has no element with that id.

reference/api.md:9:44 warning broken_link Link "./api-reference.md" goes to /docs/reference/api-reference, which no page or file of this docs set serves after this sync.
reference/api.md:88:1 info code Code block language "nginx" is not loaded, so it is rendered as plain text. Add it to code.langs to highlight it.
```

- **Renderer findings** come from payload-markdown itself (unknown themes, unclosed or stray
  directives, directive markers inside list items, code languages that are not loaded), so they
  always match the renderer version your site runs. Pages render with the docs collection's
  payload-markdown settings, plus `sync.diagnostics.renderer` for options your docs pages pass.
- **Links and anchors** are resolved the way docs pages serve them: relative `./` and `../`
  links, `index.md`, `slug` overrides and absolute links under the docs set must reach a page or
  file the docs set serves after the sync (`broken_link`), and a `#fragment` must match an element
  id on the target page, headings and raw-HTML ids included (`broken_anchor`). External URLs,
  images and other docs sets' routes are not checked.
- **Where they show up.** `pmdocs push` prints them after the summary, one
  `path:line:col severity code message` line per finding, grouped by file; `--json` adds the
  server's report as `diagnostics`. The sync run stores every finding, the docs set keeps the
  counts and the first findings (shown in the **Generated Docs** panel), and the `docsSyncRuns`
  MCP tool returns them.
- **Which pages.** A sync checks the pages it creates or changes, and every page when it removes
  or moves a route or a changed page loses a heading id (other pages may link to them).
  `--full-check` checks every page, for example after upgrading payload-markdown.

Findings never block a sync on their own, and sync summaries and warnings are unchanged.

The check is bounded: each request has a render budget (15 seconds and 500 pages by default,
`sync.diagnostics.budget`; changed pages go first, and pages left over are reported as
unchecked), one server process runs one check at a time, and `--full-check` from a GitHub
pull-request token is ignored unless `sync.diagnostics.allowFullCheckFromPullRequests` is on.
Nothing in the check can make a sync fail with a server error: a page that cannot be rendered
or checked is reported as an error finding, and renderer exception text stays in the server log.

## `pmdocs plan --endpoint`

`pmdocs plan` could only plan locally, against JSON exports of existing records. With
`--endpoint` and the same credentials as `push`, it sends a signed dry run and prints the
server's plan against its current records, followed by the diagnostics. Nothing is written.
Without `--endpoint`, `plan` works exactly as before.

## Strict checks

`--strict` on `pmdocs push` or `pmdocs plan --endpoint` turns every warning and error into a
failure, and checks every page. The server rejects a strict sync with `diagnostics_failed` before
any doc, asset or docs set field is written, and records a failed sync run with the findings so
the admin shows why; a strict plan shows the findings and exits 1. Info findings never fail, but
pages the budget left unchecked do. The
new docs set setting **Strict Markdown checks** (Sync tab) makes every sync of that docs set
strict, whichever `pmdocs` version sends it; older versions see the findings as error issues.

## Compatibility

- **Older `pmdocs`, new server.** Requests are unchanged and keep working; the server checks and
  stores the results, which older versions do not print.
- **New `pmdocs`, older server.** Without `--strict` or `--full-check` the request body is
  byte-identical to before. A `--strict` request is sent as manifest version 2, which older
  servers refuse before doing anything, so it is never applied unchecked: `pmdocs` exits 1 with
  `diagnostics_unavailable`. This holds for every credential, single-use OIDC tokens included.
- **Database.** Postgres apps need a migration for three new columns (`docs_sync_runs.diagnostics`,
  `docs_sets.strict_checks` and `docs_sets.sync_diagnostics`, plus their versions); no data step.
  Existing docs sets are not strict. See *Upgrading to 1.4* in the docs.
- `sync.diagnostics: false` turns the checks off; strict syncs are then rejected.

## Docs pages

- **Fix:** links whose label contains a code span, such as ``[`docs/stack.toml`](/reference/stack-toml)``,
  are now rewritten to their docs route like any other link. They used to be left as written and
  404ed on docs sets not served at `/`. Links written inside a code span are still left alone.

- `PayloadMarkdownDocsPage` accepts renderer options (`themes`, `palettes`, `code`, `overrides`,
  and `rendererProps` for any other `MarkdownRendererProps`) and forwards them to
  `MarkdownRenderer`. Pages that pass none render exactly as before.
- `rewritePayloadMarkdownDocsLinks` and its option types are exported from
  `payload-markdown-docs/next`.
- The formatting reference no longer lists six directives: it points to the payload-markdown
  skill and directive spec, which are the source of truth. Run `pmdocs skill update` in docs
  repositories so agents learn to read diagnostics and use `--strict`.

## Homebrew on macOS 15, without a tap trust step


### Builds on macOS 15 Sequoia

`brew install valkyrianlabs/tap/pmdocs` builds pmdocs from source, and on macOS 15 the build
failed: that SDK's C++ library has no floating-point `std::from_chars`, which pmdocs used to read
numeric frontmatter such as `order`. pmdocs now parses those numbers with the C library in the "C"
locale and builds with the macOS 15 SDK on Apple silicon and Intel. Parsed values are unchanged on
every platform. CI now builds the formula on macOS 15 as well as the latest macOS.

### No tap trust step

Current Homebrew refuses to load formulae from a third-party tap that you have not trusted. The
install instructions used to say `brew tap valkyrianlabs/tap` and then `brew install pmdocs`, and on
current Homebrew that fails with "Refusing to load formula valkyrianlabs/tap/pmdocs from untrusted
tap". The README and the installation and CLI reference pages now give a single command:

```bash
brew install valkyrianlabs/tap/pmdocs
```

The full name taps `valkyrianlabs/tap` when needed and trusts only the `pmdocs` formula. You don't
run `brew tap` or `brew trust`, and later `brew upgrade` (or `brew upgrade pmdocs`) keeps it
current.

If you installed with `brew tap` and the short name before Homebrew required tap trust, `brew upgrade`
now skips `pmdocs`. Run `brew upgrade valkyrianlabs/tap/pmdocs` once and it is trusted from then
on. In a `Brewfile`, use `brew "valkyrianlabs/tap/pmdocs", trusted: true`.
