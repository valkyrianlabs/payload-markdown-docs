# Reference Docs: Entries, `:ref` and Set Indexes

Reference material (options, commands, config keys, env vars, paths, exit codes,
matrices, terms) is written as payload-markdown **entries**: rows of a
`docs-table` or standalone `:::entry` blocks. Each entry has a stable row id.
Read the sibling payload-markdown skill (`reference/payload-markdown-directives.md`,
`reference/directive-spec.json`) for the table and entry syntax; this file covers
what pmdocs adds across pages.

## Writing entries

- Put each table where it belongs in the page; keep the rows readers need.
- Give tables a caption (`::docs-table[orbit prune]{kind="options"}`): the caption
  is part of how references name a row (`orbit prune --keep`).
- Prefer a kind (`options`, `commands`, `fields`, `env`, `paths`, `exit-codes`,
  `matrix`, `problems`, `terms`, ...) over hand-rolled columns.
- Mark versions inside the entry with `:since[1.5]` / `:deprecated[2.0]`.
- Bind values to the code with `pmdocs facts` where the source knows them
  (`reference/facts.md`). Bindings are optional; ids are independent of labels.

## `:ref` across the site

`:ref[orbit prune --keep]` links to an entry. payload-markdown resolves it on the
page first; pmdocs then looks in the other pages of the docs set (sidebar order)
and then in the site's other published docs sets, with the same matching rules
(fact id, key, then caption + path suffix covering the entry's name; best match
wins, ties go to the first page).

- Name the target precisely enough to be unique on the site.
- `:ref[label]{to="orbit prune --keep"}` when the text should read differently.
- `:ref[#heading-id]` names an id on the same page only.
- A target nothing resolves is payload-markdown's `unresolved-ref` (warning). The
  sync reports it like a broken link; `pmdocs plan --endpoint ... --strict` exits
  1 on it and a strict sync is rejected. Fix the reference (or the entry name);
  never remove the check.

## Indexes

- `:::index{kind="option"}` lists the entries of the page (payload-markdown).
- `:::index{kind="option" scope="set"}` lists the entries of the whole docs set,
  grouped by page and table, as Markdown links (pmdocs). `kind`, `since`,
  `deprecated`, `sort` and the label work as on a page index; `theme`, `palette`
  and `#id` apply to page indexes only.
- Close both right after the marker:

```md
:::index[All options]{kind="option" scope="set"}
:::
```

The payload-markdown checker reports `unknown attribute on index: scope` for a set
index. That finding is expected in a pmdocs docs package; every other finding of
the checker still applies. The sync checks the block's other attributes.

## What the site does with entries

At sync the server stores each rendered page's outline (headings and entries).
It feeds cross-page `:ref`, set indexes, the docs page's "On this page" rail, the
`Reference Index` at the end of `llms-full.txt`, and the MCP tool `docsFind` with
`symbol` (look up an entry and its URL). Pages synced while sync checks were off,
or before the server had this feature, have no outline until a sync renders them:
`pmdocs push --full-check` indexes every page once.
