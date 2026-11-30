# Sync Safety Model

The sync workflow is authenticated and server-owned.

Important concepts:

- `source.id` maps to a Payload Admin docs set.
- The docs set slug, optional group, and `routeMode` determine the route base.
- Human docs are manifest `files`.
- Skills are manifest `assets`; AI discovery files are generated from synced
  docs and skills unless custom static fallback assets are explicitly provided.
- Access records own reusable authentication trust.
- The manifest does not choose target collections or fields.
- CLI `push` defaults to sync mode; `--dry-run` is the explicit validation-only mode.
- `sync.allowWrites: true` is required for `mode: "sync"`.
- `sync.allowPublish: true` and `target.enableDrafts: true` are required for publishing.
- `sync.allowHardDelete: true` is required for hard delete.
- Archive is safer than delete.
- Manual edit conflicts abort before writes.
- Every dry run and sync renders the pages it creates or changes with
  payload-markdown and reports the renderer's diagnostics plus broken links
  (`broken_link`) and anchors (`broken_anchor`), and `:ref` targets that no page
  of the site has (`unresolved-ref`, see `references.md`). They are
  informational unless strict checks apply.
- Strict checks (`--strict`, or the docs set setting "Strict Markdown checks")
  check every page; the server then rejects a sync with any warning or error
  (`diagnostics_failed`, no docs written, a failed sync run records why), and a
  dry run exits 1. Pages the render budget left unchecked
  (`check_budget_exhausted`) fail strict checks too; report that instead of
  retrying in a loop.
- Anchors: raw-HTML ids are rendered as `user-content-<id>`; link to that form.
- Diagnostics are payload-markdown's own findings. Do not work around them
  (for example by dropping `--strict` or turning the docs set setting off);
  fix the Markdown, or report the finding if it looks wrong.

Ed25519 signed pushes verify:

- key id
- timestamp skew
- nonce replay
- body SHA-256
- Ed25519 signature
- manifest validity

GitHub OIDC pushes verify:

- bearer JWT signature through GitHub JWKS
- docs set slug as audience
- trusted owner/repository and docs set branch
- advanced workflow refs only when explicitly enabled on the docs set
- pull request policy
- JWT `jti` replay protection
- body SHA-256
- manifest validity

Do not bypass failed auth or body verification. Fix the key, endpoint, docs set
slug, body, or server config.
