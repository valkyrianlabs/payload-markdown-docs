# Docs sync contract vectors

The docs sync protocol is implemented twice:

- the **server** (authoritative): TypeScript in `src/sync/*` and
  `src/security/*`;
- the **native CLI** `pmdocs`: C++ in `cli/src/docs.cpp`, which builds,
  validates, plans, signs and uploads manifests before the server sees them.

Every behaviour both sides must agree on is pinned by the JSON files in
`vectors/`. The same files run from:

| Side | Runner | Command |
|---|---|---|
| TypeScript | `src/sync/contracts.spec.ts` | `pnpm exec vitest --run src/sync` |
| C++ (`pmdocs`) | `cli/tests/contract_tests.cpp` (doctest, reads the files through `PMDOCS_CONTRACT_VECTORS_DIR`, set by Meson) | `meson test -C <build> 'pmdocs contract vectors'` |

The C++ side keeps the protocol in `cli/src/sync_contract.cpp`
(`pmdocs::contract`, declared in `cli/include/pmdocs/contract.hpp`); each
function names its TypeScript twin.

When the two implementations disagree, the server's behaviour is the contract
(it decides what is accepted). Change a vector only together with both
implementations, and only when the server behaviour is meant to change.

## Format and versioning

Each file is a JSON object with `contractVersion` (currently `1`), a
`description`, and one or more case arrays. Every case has inputs and an
`expect` object. Bump `contractVersion` in every file when a vector's meaning
(not just its content) changes; runners assert the version they understand.

| File | Pins |
|---|---|
| `routes.json` | docs path normalization, `index` stripping (ASCII case-insensitive), slug replacement, route-base prefix stripping, unservable/whitespace route segments |
| `titles.json` | title inference from the first H1, filename fallback, frontmatter title precedence |
| `frontmatter.json` | the supported YAML subset, issue/warning codes **and messages**, body content |
| `asset-routes.json` | asset route derivation and confinement of client-supplied routes |
| `manifests.json` | whole-manifest validation (issue/warning codes and paths, in order), derived routes/titles, in-manifest route collisions, the optional `project` and `checks` objects |
| `signing.json` | SHA-256, canonical signing string, endpoint path extraction, deterministic Ed25519 request signatures (RFC 8032 test key in PEM, base64 DER and OpenSSH form) |
| `limits.json` | compact JSON request-body serialization (byte length and SHA-256) and the body-size decision |
| `content-types.json` | the asset content-type allowlist and extension mapping |
| `utf8.json` | strict UTF-8 validity |
| `diagnostics.json` | the sync response's `diagnostics` object: how the server builds it (sorting, counts, truncation, strict verdict), the one-line format both sides print, and how `pmdocs` reads responses from older and newer servers |
| `project.json` | the manifest `project` object (title, description, categorized stack): codes, paths, limits and normalization; `docs/stack.toml` conversion (C++ only) |

## Contract rules (version 1)

### Text

- A leading UTF-8 BOM (U+FEFF) is removed before frontmatter detection; parsed
  content never starts with a BOM.
- Line endings are CRLF, lone CR or LF.
- "Trim" means `String.prototype.trim` (ECMAScript whitespace and line
  terminators, including NBSP and U+FEFF).

### Frontmatter

- Frontmatter starts when the first line is exactly `---` and ends at the next
  line that trims to `---`. A missing closing line is an error.
- Top-level lines are `key: value`; keys match `[A-Za-z_][A-Za-z0-9_-]*`.
  Known fields: `title`, `navTitle`, `description`, `order`, `draft`, `status`,
  `slug`, `tags`, `dependencies`, `redirectFrom`. Other keys produce a warning
  and are ignored together with everything indented below them.
- Full-line `#` comments are ignored. Trailing ` # ...` text is part of the
  value (no inline comments).
- One pair of matching outer quotes (`"..."` or `'...'`, length >= 2) is
  removed; escapes are not interpreted.
- List fields accept `- item` lines or a single-line flow list `[a, "b, c"]`
  (no nesting, a trailing comma is allowed, empty items are not).
- Nested or multi-line values and YAML block scalars (`|`, `>`) on known fields
  are errors; they never override other fields.
- `order` uses ECMAScript `Number()` semantics on the unquoted value: decimal
  numbers, unsigned `0x`/`0o`/`0b` integers; the result must be finite. An empty
  value is `0` with a warning. `0x1p3`, `-0x10`, `1_000`, `Infinity` are errors.
- `slug` must match `[A-Za-z0-9][A-Za-z0-9-]*`; an empty slug is ignored with a
  warning. `draft` is `true`/`false`; `status` is `draft`/`published`.
- An empty `title` is kept in the frontmatter but ignored for the page title
  (warning).

### Routes

- Paths are relative, use `/` (backslashes are converted), may start with
  `./`, must not contain empty, `.` or `..` segments, and must end in lowercase
  `.md`.
- A final `index` segment is removed, compared ASCII case-insensitively
  (`index.md`, `Index.md` and `INDEX.md` all map to their directory).
- Leading path segments equal to the route base segments are stripped
  (case-sensitive); then a `slug` replaces the last segment (except `index` on
  an index file).
- Route segments containing `?`, `#` or a control character (U+0000-U+001F,
  U+007F-U+009F) are errors (`invalid_route`); segments containing other
  whitespace are warnings (`route_whitespace`).
- Two entries deriving the same route are an `exact_route_collision` (the sync
  endpoint answers `route_collision`); routes equal up to ASCII letter case are a
  `case_insensitive_route_collision` (reported as a warning by `pmdocs`).

### Titles

The page title is the frontmatter `title` when non-empty, else the first
top-level level-1 heading, else a filename-derived title.

- ATX (`# Title`, up to three leading spaces, `#` followed by space, tab or end
  of line, optional closing `#` sequence preceded by space) and setext
  (`Title` + `===`) headings count. Fenced code (backtick/tilde), indented code
  (4+ columns), blockquotes and list items are skipped.
- Inline markup is stripped: code spans keep their content, links/images keep
  label/alt text, autolinks keep their target, backslash escapes are resolved,
  and matched `*`, `_`, `~` delimiter runs of equal length (CommonMark flanking
  rules, ASCII-only whitespace/punctuation classes) are removed. Raw HTML and
  entities are kept as written.
- The filename fallback splits the file (or, for `index.md`, directory) name on
  `-`, `_` and whitespace and upper-cases the first UTF-16 code unit of each
  part with `String.prototype.toUpperCase` (so astral characters are unchanged);
  an empty result becomes `Untitled`. `pmdocs` uses a table generated from
  Node (`tools/dev/generate-js-uppercase-table.mjs` writes
  `cli/src/js_uppercase_table.inc`); regenerate it when the server's Node
  Unicode version changes.

### Assets

- `skill` routes are always derived from the docs set
  (`<assetRouteBase>/skills/<path below skills/<source>/>`); a client route is
  ignored with an `asset_route_ignored` warning when it differs.
- `llms`/`llms-full` routes must be `/llms.txt`/`/llms-full.txt` or that file
  directly under the asset route base.
- `static` routes must be the asset route base or below it.
- Client routes must not contain `.`/`..` segments, `%`, `?`, `#` or control
  characters (`invalid_asset_route`).
- Clients emit only `text/markdown`, `application/json`, `application/yaml` and
  `text/plain`, each with `; charset=utf-8`, chosen by extension.

### Size

The binding limit is the UTF-8 byte length of the compact JSON request body;
the server answers 413 when it exceeds `maxBodyBytes` (default 5,000,000).
Clients must measure the exact body they send. JSON serialization is
byte-identical on both sides (`JSON.stringify` and nlohmann `dump()`: only `"`,
`\` and control characters are escaped, non-ASCII is emitted raw).

### Encoding

Docs and asset files must be valid UTF-8 (WHATWG strict decoding).

### Project metadata

`pmdocs` reads `docs/stack.toml` (at the docs root; agents maintain it) and
sends it as the optional manifest key `project`. The server never parses TOML;
both sides validate the normalized wire object with the same rules.

```json
{
  "title": "Vaulthalla",
  "description": "The Final Cloud — encrypted storage.",
  "stack": [{ "category": "languages", "items": [{ "name": "C++23" }] }]
}
```

- `project` absent: nothing about the docs set's project metadata changes (old
  clients, or no `stack.toml`). `project` present but not an object:
  `invalid_project`.
- `title`, `description`: optional. When present they must be non-blank strings
  after trimming. `title` is a single line (no control characters, at most 256
  UTF-8 bytes). In `description`, CRLF and CR become LF, and tab and LF are the only
  control characters allowed (at most 2048 bytes).
- `stack`: optional. Absent means "unchanged"; `[]` clears. Each entry is
  `{ "category", "items" }`, and `category` is a key matching
  `[A-Za-z0-9][A-Za-z0-9_-]*` (at most 64 bytes). Categories are free-form:
  there is no fixed list. Each item is `{ "name" }`, a non-blank single-line
  string of at most 128 bytes.
- Duplicate category keys, and duplicate item names within one category, are
  errors. Both comparisons are ASCII case-insensitive after trimming.
- Limits: 32 categories, 64 items per category, 256 items in total
  (`stack_limit_exceeded`).
- A category with no items is dropped with an `empty_stack_category` warning.
  Unknown keys on the project, a category or an item are dropped with an
  `unknown_project_field` warning, so newer clients can add optional
  properties without breaking older servers.
- Order is preserved: categories in document order, items in array order.
- Issue paths name `stack.toml` keys (`project.title`, `stack.languages[1].name`,
  `stack[3]` for an invalid category key), so one message serves both the CLI
  and the sync response.
- In whole-manifest validation, `project` is validated after files and assets.

`stack.toml` conversion (`stackToml` cases, C++ only):

- A syntax error, such as a duplicate key, is `invalid_stack_toml` (path
  `stack.toml`), and the message carries the line and column.
- `[project]` supplies `title` and `description`. Every `stack.<category>` must
  be an array of tables (`[[stack.languages]]`, or an inline array of inline
  tables). Categories keep their position in the file.
- A file without a `stack` table converts to `stack: []` with a `missing_stack`
  warning: an existing file is authoritative and clears the synced stack.
- Unknown top-level keys warn with the key as the path. Unknown `[project]` keys
  warn as `project.<key>`.

### Sync checks

`pmdocs push --strict` / `--full-check` (and `pmdocs plan --endpoint ... --strict`) send the
optional manifest key `checks`. Without those flags the key is absent and the request body is
byte-identical to older clients'. Older servers ignore it (they accept unknown manifest keys).

```json
{ "checks": { "strict": true, "full": true } }
```

- `checks` absent: both flags are false; the docs set's own setting (Strict Markdown checks)
  still applies on the server.
- `checks` present but not an object (including `null`): `invalid_checks` (path `checks`).
- `strict`, `full`: optional booleans. Any other type is `invalid_checks` (path
  `checks.strict` / `checks.full`).
- Unknown keys are dropped with an `unknown_checks_field` warning (path `checks.<key>`), so newer
  clients can add checks without breaking older servers.
- In whole-manifest validation, `checks` is validated after `project`.
- `version` is `1`, or `2` when the request requires strict checks: a version 2 manifest must
  have `checks.strict: true` (otherwise `invalid_version`). Servers that predate sync diagnostics
  accept only version 1 and answer version 2 with `invalid_manifest` / `invalid_version` before
  any database access, so a strict request can never be applied unchecked, whatever the
  credentials. `pmdocs` sends version 2 exactly when it sends `checks.strict: true`.

### Sync diagnostics

Every sync response from a server that checks (payload-markdown-docs 1.4 and later) carries a
`diagnostics` object; its presence is how `pmdocs` tells such servers from older ones. A rejected
strict sync (`diagnostics_failed`, HTTP 422) carries it next to `error`.

```json
{
  "counts": { "error": 0, "info": 1, "warning": 2 },
  "items": [
    {
      "code": "unknown-theme",
      "column": 1,
      "line": 7,
      "message": "Unknown theme \"warning\" on \"callout\". Falling back to \"soft\".",
      "path": "index.md",
      "severity": "warning",
      "source": "theme"
    }
  ],
  "omitted": 0,
  "pages": { "checked": 2, "total": 5, "unchecked": 0 },
  "passed": true,
  "scope": "changed",
  "status": "checked",
  "strict": false,
  "version": 1
}
```

- Items come from payload-markdown's renderer (its `source` and `code`, unchanged), from pmdocs
  link checks (`source: "link"`, `broken_link`, `broken_anchor`) and from the check itself
  (`source: "sync"`, codes below).
  pmdocs never validates directives itself.
- `line`/`column` are 1-based positions in the source file, frontmatter included. Optional keys
  (`code`, `column`, `line`, `path`) are omitted when unknown; `path` is absent for findings about
  the whole docs set.
- Items are sorted by `path` (code-unit order; no path first), then `line`, `column` (missing
  positions first) and report order, and capped at 1,000 (`omitted` counts the rest; `counts`
  always cover everything).
- `passed` is false exactly when `strict` is true and a warning or error exists. Info never fails.
- Messages are capped at 300 code points (the last one an ellipsis).
- `pages.unchecked`: pages in scope that the render budget left unchecked (with a
  `check_budget_exhausted` item, an error under strict checks). `ignored` (optional): requested
  checks the server did not honour, such as `checks.full` from a pull-request token.
- Sync item codes: `page_not_rendered`, `link_check_failed`, `check_budget_exhausted`,
  `full_check_ignored`, `diagnostics_unavailable`, `diagnostics_disabled`.
- `status`: `checked`, `disabled` (`sync.diagnostics: false`) or `failed` (the check could not
  run; see `items`). `scope`: `changed` or `full`.
- One line per item: `path:line:col severity code message`, with `:col` only after a line,
  `:line` only when known, `(docs set)` for a missing path and `source` for a missing code. Before
  printing, C0 and C1 control characters (ESC included) become `?`, tab, CR and LF a space.
- Readers ignore unknown keys, treat an unknown severity as `warning` and skip items without a
  string `message`, so newer servers can add fields.
- `pmdocs` fails a command (exit 1) when `passed` is false, or when `--strict` was given and the
  response has no `diagnostics` object (the server could not check).
