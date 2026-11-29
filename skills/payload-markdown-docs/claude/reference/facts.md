# Source-Backed Reference Tables (`pmdocs facts`)

Reference tables (options, config keys, fields, exit codes) are written by hand
where they read best, and bound to **facts** extracted from the code. `pmdocs
facts` fills blank cells from the source and fails CI when a cell contradicts
it. Nothing is generated into a page: the values stay in the Markdown.

## Model

- A fact is a flat record: an id `<source>:<rest>` and fields with JSON scalar
  values. A field the fact does not have means "the source does not know": the
  cell is the author's. An explicit `null`, `false`, `0` or `""` is checked.
- Facts exist only while a command runs. Every command extracts afresh; a source
  that fails (non-zero exit, timeout, no output, a malformed line, a duplicate
  id) makes the command exit `3` with nothing reported or written. Never work
  around that with a saved copy of the facts.
- Sources are declared in `{{docsRoot}}/facts.toml`:

```toml
[[source]]
name = "cli"
run = ["python3", "docs/_tools/cli-facts.py", "build/usage.json"]   # no shell; runs in root

[[source]]
name = "config"
scan = ["src/config/*.hpp"]                                          # built-in @fact scanner
```

`root` (default: the parent of the docs directory), `spec` (a site
`directive-spec.json`) and per-source `timeout` (seconds, default 120) are
optional. Unknown keys are errors.

## Workflow

1. **Find the most authoritative source** in the codebase: a usage registry, an
   OpenAPI file, a schema, config structs. Write `docs/_tools/<name>-facts.*`
   once and commit it. It prints one JSON object per line: `id` (starting with
   `<name>:`), scalar fields, optional `_source` (`path:line`). It decides what is
   public and keeps summaries to one sentence. Use `@fact` markers only for
   values no registry covers:

   ```cpp
   uint32_t max_parts_in_flight = 4;  // @fact config:transfer.max_parts_in_flight
   auto max_part_bytes = 64ull << 20; // @fact config:transfer.max_part_bytes value=67108864
   ```

   The scanner reads `key=value` pairs and a plain literal assigned on the same
   line (as `value`); it never evaluates expressions.
2. **See what exists:** `pmdocs facts ls <prefix>`, `pmdocs facts show <id>`, then
   `pmdocs facts scaffold <id>` prints a ready `::docs-table` and pipe table.
3. **Paste it where it reads best and prune it.** Drop rows readers do not need,
   write the summaries and the prose around the table. Bind what the source
   knows and write the rest by hand; a row the source does not have is marked
   with a `fact` column value of `-`.
4. **`pmdocs facts fill`** writes blank bound cells (`--dry-run` first), then
   **`pmdocs facts check`**. Fix every error it prints.
5. **When `check` shows the source is wrong or thin, fix the source registry**
   (or the extractor), not the table. `keep="<row key>:<field>"` on the table is
   the last resort, for a source that cannot be changed.
6. **Wire `pmdocs facts check` into CI after the build** that produces the
   registry the extractors read.

## Binding syntax

- `::docs-table[Caption]{kind="options" from="cli:remote create"}` directly above
  a pipe table, or the `:::docs-table … :::` container with `:::entry` blocks.
- Implicit binding: `from` + joiner + the row's key (the name with `<…>`
  positionals removed). The joiner is empty when `from` ends with `:`, else the
  table's tree separator, else a space.
- Explicit binding: a `fact` column, or `fact="…"` on an `:::entry` (full id, or
  relative to `from`). `-` means "this row is the author's".
- Headers map to fields through the kind's aliases (`Meaning` is `summary`), else
  their slug (`Max parts` is `max_parts`).
- `complete` makes missing source rows an error; `omit="--json, --owner"`
  exempts deliberate gaps.

## What check reports

`path:line:col: code: message`, errors first:

- `drift` (error): the cell and the fact disagree; the message gives both and the
  fact's `_source`.
- `unknown-fact` (error): no source has the bound id (a typo, or removed from the
  code). `unknown-source` (error): the id's source is not declared.
- `incomplete` (error): a `complete` table misses source rows.
- `invalid-binding`, `duplicate-key` (error): malformed binding attributes, or two
  rows binding the same key.
- `fillable` (note): `fill` would write this blank cell.

Blank cells, fields the source lacks, the summary (prose) and rows a
non-`complete` table leaves out are never reported. Values compare by value:
code marks and escapes do not matter, booleans accept `yes`/`no`/`on`/`off`,
numbers compare numerically only when the fact's value is a number, and `null`
matches a blank cell or `—`.

Exit codes: `0` ok, `1` findings, `2` configuration or usage, `3` extraction
failure.

## Other commands

- `pmdocs facts fill --fix` also rewrites drifted cells (never `keep` ones, never
  the summary). Only the cell's text changes.
- `pmdocs facts unused [<prefix>]` lists facts bound nowhere (for example
  undocumented commands); `--exit-code` exits `1` when there are any.
- `pmdocs facts export` prints the facts as JSON Lines, for inspection.
