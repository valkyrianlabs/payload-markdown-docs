# Payload Markdown Docs release notes

<!-- vl-release:entry version=1.5.1 -->
## 1.5.1 — Docs pages defer to a host layout's own breadcrumbs and previous / next

_Released 2026-12-01_

1.5.0 added breadcrumbs and previous / next links to every docs page. A site whose own docs
layout already drew them showed both twice. `PayloadMarkdownDocsPage` now defers to the host:

- With `renderSidebar={false}` (the site's layout draws the docs navigation) the page renders
  no breadcrumbs and no previous / next. Pass `renderBreadcrumbs` or `renderPagination` to get
  the pmdocs ones.
- Otherwise the page renders both and hides one when the layout already has it: a `nav`
  labelled "Breadcrumb", a `nav` whose label contains "pagination" or "previous", or
  `rel="prev"` / `rel="next"` links. Other markup can be marked with
  `data-payload-markdown-docs-host="breadcrumbs pagination"`.
- `true` always renders the pmdocs one, `false` never does. The "On this page" rail is unchanged.

No database change. The agent skills describe this as handled behaviour.

<!-- vl-release:entry version=1.5.0 -->
## 1.5.0 — Reference docs: cross-page references, set indexes, reference page chrome and `pmdocs facts`

_Released 2026-11-30_

**Database migration required when upgrading from 1.4:** one additive JSON column, `outline`, on
the docs collection (and `version_outline` on its versions table when docs drafts are on). Run
`pnpm payload migrate:create` and `pnpm payload migrate`, or apply the statements the package
ships as `docsOutlineMigrationSql()` in `payload-markdown-docs/migrations`. See
[Upgrading to 1.5](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/reference/upgrade-1-5).
Upgrading from 1.3 needs the 1.4 migration as well (below).

### Reference entries across the docs site

payload-markdown 1.9.2's reference entries (`docs-table` rows and `:::entry` blocks), `:ref` and
`:::index` now work across pages:

- `:ref[orbit prune --keep]` resolves to an entry on another page of the docs set, then of the
  site's other docs sets, with payload-markdown's matching rules. Docs pages link it to the row.
- `:::index{kind="option" scope="set"}` lists the entries of every page of the docs set, grouped
  by page and table, with the page index's filters.
- **A `:ref` that resolves nowhere is reported at sync** (payload-markdown's `unresolved-ref`, a
  warning like a broken link), and **fails a strict sync**: nothing is written.
- Every sync stores the headings and entries of the pages it renders (the page outline). After
  upgrading, run `pmdocs push --full-check` once so every page has one.
- `llms-full.txt` turns `:ref` into links and `:::index` into the lists it shows, and ends with a
  `Reference Index` of every entry with its URL.
- The MCP tool `docsFind` takes `symbol` to look up an entry (name, kind, summary, version notes)
  and the URL of its row.

See [Cross-Page References](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/workflow/references).

### Reference page chrome

`PayloadMarkdownDocsPage` now shows breadcrumbs above the page, previous and next links below it,
and on wide screens an "On this page" rail with the page's headings and reference entries.
Opening a link to a collapsed reference-table row reveals it (payload-markdown's client). Each
part can be turned off (`renderBreadcrumbs`, `renderPagination`, `renderRail`) or rendered in your
own layout from the new `/next` helpers and components. See
[Route Adapter](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/frontend/route-adapter#reference-pages).

The development dependency moves to payload-markdown 1.9.2. The peer range stays
`^1.8.1`: with an older payload-markdown, outlines have headings only and references stay text.

### Source-backed reference tables with `pmdocs facts`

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

### The 1.4 database migration, shipped with the package

**Upgrading from 1.3: one database migration is required.** 1.4.0 added five columns (sync
diagnostics and the "Strict Markdown checks" setting). An app updated without them fails to build
or start with `column docs_sets.strict_checks does not exist`.

`pnpm payload migrate:create` generates the migration as before. The package now also ships the
statements, as `docsSyncDiagnosticsMigrationSql()` in `payload-markdown-docs/migrations`, for a
hand-written migration that a deploy running `payload migrate` applies. Every statement uses
`IF NOT EXISTS`. See [Upgrading to 1.4](https://docs.valkyrianlabs.com/plugins/payload-markdown-docs/reference/upgrade-1-4).

<!-- vl-release:entry version=1.4.1 -->
## 1.4.1 — Synced assets larger than 40,000 characters

_Released 2026-11-28_

A synced asset (a skill file, for example) larger than 40,000 characters passed validation and
then failed the whole sync when it was applied, with "Sync apply failed" and nothing written.
The limit was Payload's default for the field that stores asset content, far below the 500 KB a
file may have. Assets up to the manifest limits are stored now. No database change is needed.

<!-- vl-release:entry version=1.4.0 -->
## 1.4.0 — Markdown diagnostics and link checks at sync; Homebrew on macOS 15

_Released 2026-11-28_

### Markdown diagnostics at sync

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

### `pmdocs plan --endpoint`

`pmdocs plan` could only plan locally, against JSON exports of existing records. With
`--endpoint` and the same credentials as `push`, it sends a signed dry run and prints the
server's plan against its current records, followed by the diagnostics. Nothing is written.
Without `--endpoint`, `plan` works exactly as before.

### Strict checks

`--strict` on `pmdocs push` or `pmdocs plan --endpoint` turns every warning and error into a
failure, and checks every page. The server rejects a strict sync with `diagnostics_failed` before
any doc, asset or docs set field is written, and records a failed sync run with the findings so
the admin shows why; a strict plan shows the findings and exits 1. Info findings never fail, but
pages the budget left unchecked do. The
new docs set setting **Strict Markdown checks** (Sync tab) makes every sync of that docs set
strict, whichever `pmdocs` version sends it; older versions see the findings as error issues.

### Compatibility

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

### Docs pages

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

### Homebrew on macOS 15, without a tap trust step


#### Builds on macOS 15 Sequoia

`brew install valkyrianlabs/tap/pmdocs` builds pmdocs from source, and on macOS 15 the build
failed: that SDK's C++ library has no floating-point `std::from_chars`, which pmdocs used to read
numeric frontmatter such as `order`. pmdocs now parses those numbers with the C library in the "C"
locale and builds with the macOS 15 SDK on Apple silicon and Intel. Parsed values are unchanged on
every platform. CI now builds the formula on macOS 15 as well as the latest macOS.

#### No tap trust step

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

<!-- vl-release:entry version=1.3.1 -->
## 1.3.1 — Project metadata, a public projects API and a consumer package

_Released 2026-10-18_

Docs repositories can now describe the product they document, and other sites can list those
products without copying anything into their own CMS.

### Project metadata from `docs/stack.toml`

Agents (or people) keep an optional `docs/stack.toml` next to `docs/index.md`. It holds a title, a
description and the technology stack, grouped into free-form categories:

```toml
[project]
title = "Vaulthalla"
description = "The Final Cloud — encrypted storage."

[[stack.languages]]
name = "C++23"

[[stack.libraries]]
name = "libpqxx"
```

- `pmdocs validate`, `plan`, `manifest` and `push` read it and report problems by key
  (`stack.toml: stack.languages[0].name must not be empty.`). `pmdocs` now builds with toml++.
- Each sync stores the stack on the docs set, a read-only **Technology stack** field in the admin.
  Categories and items keep their order. An empty `[stack]` clears the stack. Without the file,
  nothing changes.
- The new **Manually manage title/desc** setting decides who owns the docs set's title and
  description. New docs sets start with it off, so values from `stack.toml` apply. Existing docs
  sets behave as if it were on, so upgrading never replaces a title an admin wrote. Values the
  file does not set are never blanked, and SEO fields are never written by sync.
- The stack and agent-owned titles survive admin edits, publishing an older draft, and restoring
  a saved version.
- Default preview cards in the product hero show the stack as text pills: a few on compact cards,
  grouped by category on featured ones. Cards without a stack look exactly as before.
- The bundled agent skills explain when and how to maintain `stack.toml`. Run `pmdocs skill
  update` in docs repositories.
- A 1.3 `pmdocs` pushing to an older server warns that the stack was not synchronized. Docs
  still sync.

### Public projects API (opt-in)

`publicApi: { projects: true }` serves `GET /api/documentation/projects` (with an optional
`?group=` filter) and `GET /api/documentation/projects/:slug`. They list every published docs
set as a small allowlisted object: title, description, SEO metadata with the usual fallbacks,
absolute product and docs URLs, the docs group and the stack. Repository, OIDC, workflow and sync
settings are never exposed. Responses carry `schemaVersion: 1`, a content-derived strong `ETag`
with `304 Not Modified` support, and public cache headers.

### `payload-markdown-docs-consumer`

This new package (also published as `@valkyrianlabs/payload-markdown-docs-consumer`), released
with the same version, reads the projects API from any number of
sites. It has no dependencies (no Payload, Next.js or React). It fetches sites concurrently,
validates `schemaVersion`, and segments the results by site and then by docs group, plus a flat
list. Keys are scoped to their site (`valkyrianlabs/docs`). A failing site is reported without
hiding the others.

### Upgrading

Postgres apps need a migration for four new, nullable `docs_sets` columns (and their versions).
No data step is needed. See *Upgrading to 1.3* in the docs.

### APT signing key updates arrive through upgrades

`pmdocs` now recommends `valkyrianlabs-archive-keyring`, the package that carries the Valkyrian Labs
APT repository's signing key. Installing `pmdocs` from the repository installs it (APT installs
recommended packages by default), and from then on any change
to the key (such as the removal of its expiry date) reaches the machine through normal upgrades
instead of a manual re-download.

- The package owns `/usr/share/keyrings/valkyrianlabs.gpg`. An unmodified copy of the key at
  `/etc/apt/keyrings/valkyrianlabs.gpg` (the path the installation docs used) is replaced by a link to
  it, so existing `signed-by=` source lines keep working unchanged; a modified file is left alone.
- It is a recommendation, not a hard dependency, so the standalone `.deb` from a GitHub release still
  installs on a system without the repository configured. On machines that already have `pmdocs`,
  install the keyring once with `sudo apt install valkyrianlabs-archive-keyring`.

<!-- vl-release:entry version=1.2.0 -->
## 1.2.0 — payload-markdown-docs, MCP agent tools and skills that stay current

_Released 2026-10-16_

### `pnpm add payload-markdown-docs`

The plugin is now also published under the short name `payload-markdown-docs`:

```bash
pnpm add payload-markdown-docs payload-markdown @payloadcms/plugin-seo
```

`@valkyrianlabs/payload-markdown-docs` stays fully supported. Both names come from the same build and are released together at the same version, with identical files; the only differences are the package name and the name Payload's admin import map uses for the plugin's components, which follows whichever name you installed. Import from the name you installed (`payload-markdown-docs/next`, `payload-markdown-docs/migrations`, and so on), install only one of them, and run `payload generate:importmap` after switching.

payload-markdown works under either of its names too: `payload-markdown` (preferred) or `@valkyrianlabs/payload-markdown`. The docs content field uses the admin component of whichever is installed (detected from the components `payloadMarkdown()` registers, or from `node_modules`; set `payloadMarkdownPackage` to choose explicitly). `pmdocs install routes` writes route files that import the plugin under the name your app depends on.

### Let AI agents manage your docs over MCP

`payload-markdown-docs/mcp` plugs into Payload's official `@payloadcms/plugin-mcp`, next to payload-markdown's own MCP tools:

```ts
mcpPlugin(withPayloadMarkdownMcp(withPayloadMarkdownDocsMcp({ /* mcpPlugin options */ })))
```

Agents get 13 tools to manage the docs site: inspect docs sets, groups and docs (with sync drift), edit presentation fields (hero image, nav overrides, parent, publish date), publish and unpublish, list and inspect versions, roll back to a version Git produced, create and update docs sets and groups (titles, descriptions, SEO, routing, publishing security), manage sync access keys, and read the sync history. Every tool runs as the API key's user with Payload access control.

Git stays the source of truth for doc bodies and frontmatter. A guard on the plugin collections refuses any MCP write to a Git-owned field (`sync_owned`), whichever tool sends it, including payload-markdown's markdown write tools and plugin-mcp's generic collection tools; the sync endpoint, the admin UI and REST are unaffected. See the MCP Agent Tools docs page for setup and the full tool list.

### The payload-markdown skill is always installed

`pmdocs install skill` now always installs the `payload-markdown` skill next to the `payload-markdown-docs` skill. Previously Homebrew installs skipped it silently and Debian installs shipped an old copy. It is taken from your project's installed `payload-markdown` package when there is one, so the directive guidance matches the version your site renders with, and from the copy bundled with `pmdocs` otherwise. If neither is available the command fails instead of installing half the guidance. The `payload-markdown-docs` skill links straight into it for directives, styling, layout and the MCP content workflow.

### Skills that keep themselves current

Installed skills now record what they were installed from, and `pmdocs` notices when a newer one is available:

```bash
pmdocs skill check    # current, outdated, modified or missing per skill; exits 1 unless current
pmdocs skill update   # replaces outdated skills, keeping --docs-root and --package-manager
```

`pmdocs validate` and `pmdocs plan` print a reminder when the installed skill is stale, and the skill tells agents to run `pmdocs skill update` on their own. Skills you edited by hand are never replaced without `--force`. Re-running `pmdocs install skill` over an unedited install no longer needs `--force`.

### Docs routes and the docs nav follow docs set and group changes

Changing a docs set's group, slug or route mode, or a group's slug or parent (or deleting a group), now moves the generated docs and their assets to the new routes immediately, in the same save, instead of leaving them on the old paths until the next sync. Published docs and their drafts move together, the old and new paths are revalidated, and a change that would put docs onto routes another docs set already serves is rejected with nothing saved. Routes that are already stale from earlier changes are repaired by saving the published docs set, or all at once with `repairDocsRoutes({ payload })` from `payload-markdown-docs/migrations`.

The docs nav (`getPayloadMarkdownDocsNavItems`, the header adapters and `PayloadMarkdownDocsNavbar`) is now cached under the `payload-markdown-docs:nav` tag (exported as `PAYLOAD_MARKDOWN_DOCS_NAV_CACHE_TAG`), and the plugin expires it whenever a docs set or group changes and after every sync. Statically prerendered pages that show the docs nav in their header no longer keep serving an outdated nav. Sync and admin revalidation now expire cache tags immediately (`{ expire: 0 }`) rather than serving the stale entry once more.

### Releases

Releases are built and published with vl-release: the Debian package, the Homebrew formula (now built from a release source archive that carries both skills), both npm names and the GitHub release come from one validated build, and a failed release can simply be re-run.

<!-- vl-release:entry version=1.1.0 -->
## 1.1.0 — Security and Correctness Stabilization

_Released 2026-10-02_

Sync security defaults to admin-only access, scopes credentials to docs sets and rejects nonce replays; sync apply is transactional and protects manual edits; draft docs and docs sets stay off public surfaces (llms.txt, sitemap, marketing blocks); `pmdocs` refuses plain-http endpoints, enforces the server's body limit and reports route collisions; apps without a media collection are supported. Full notes: [v1.1.0 on GitHub](https://github.com/valkyrianlabs/payload-markdown-docs/releases/tag/v1.1.0) and the [1.1 upgrade guide](https://github.com/valkyrianlabs/payload-markdown-docs/blob/v1.1.0/docs/reference/migration.md).
