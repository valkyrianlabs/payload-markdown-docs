---
title: Upgrading to 1.4
navTitle: Upgrade to 1.4
description: Database changes and rollout notes for Markdown diagnostics and strict checks at sync.
order: 638
status: published
tags:
  - reference
  - upgrade
---

# Upgrading to 1.4

1.4 checks the Markdown it syncs: every dry run and sync renders the pages it creates or changes
with payload-markdown and reports what the renderer finds, plus broken links and anchors
([Markdown diagnostics](/workflow/diagnostics)). The findings are informational: no sync is
blocked unless strict checks are turned on.

## Database

| Table | Change |
| --- | --- |
| `docs_sync_runs` | New column `diagnostics` (JSON) |
| `docs_sets` | New columns `strict_checks` (boolean, default `false`) and `sync_diagnostics` (JSON) |
| `_docs_sets_v` | The same columns for versions (`version_strict_checks`, `version_sync_diagnostics`) |

Every change is additive and needs no data step. Existing docs sets get `strict_checks = false`,
so nothing is rejected after the upgrade.

With migrations:

```bash
pnpm payload migrate:create docs_1_4
pnpm payload migrate
```

Run the migration before the new version serves syncs: sync runs write the `diagnostics` column.
Dev schema push applies the columns on start. MongoDB needs nothing. Table names follow your
collection slugs if you changed them.

## Rollout

- **Server first, then CI.** Older `pmdocs` versions keep working against a 1.4 server: they
  send the same requests, the server checks anyway, and the results are stored on the sync run
  and the docs set (they do not print them). A docs set with **Strict Markdown checks** on
  rejects their syncs too; they show the findings as issues of the `diagnostics_failed` error.
- **New `pmdocs`, older server.** Requests without `--strict` or `--full-check` are unchanged
  and work as before. With `--strict`, `pmdocs` exits 1 with `diagnostics_unavailable`: an older
  server cannot check, and a `push` was applied unchecked. Use `pmdocs plan --endpoint ...
  --strict` in CI before `push` to fail without writing.
- **Renderer options.** If your docs pages pass renderer options to `PayloadMarkdownDocsPage`
  (new in 1.4), pass the same object to `sync.diagnostics.renderer`
  ([Sync config](/configuration/sync-config)).
- **First full check.** After upgrading payload-markdown or changing themes, run
  `pmdocs plan --endpoint ... --full-check` (or turn on strict checks, which always check every
  page) to see findings in pages that have not changed.
- **Agent skills.** Run `pmdocs skill update` in docs repositories so agents learn to read
  diagnostics and use `--strict`.
