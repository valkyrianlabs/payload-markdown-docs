---
title: Local Validation
navTitle: Validation
description: Validate, manifest, and plan docs changes before pushing.
order: 300
status: published
tags:
  - workflow
  - cli
---

# Local Validation

Local validation is the fastest feedback loop for docs authors and agents.

:::steps {variant="cards" layout="stack" numbered stepTheme="glass"}

### Validate

Run `pmdocs validate --source main-docs`.

### Inspect a manifest

Run `pmdocs manifest --source main-docs --pretty`.

### Preview a plan

Run `pmdocs plan --source main-docs`.

:::

## Validate

```bash
pmdocs validate --source main-docs
pmdocs validate ./docs --source main-docs
```

Validation checks source paths, frontmatter, asset paths, hashes, file limits,
docs set slug, and manifest shape. It also lists every file the docs walk
leaves out (symlinks, `README.MD`-style extensions, `node_modules`, and
root-level `build` / `dist` / `.next` directories) and every hidden file it
includes, so nothing is dropped silently. Pass `--skip-hidden` to exclude
hidden files and directories.

## Manifest

```bash
pmdocs manifest --source main-docs --pretty
pmdocs manifest ./docs --source main-docs --pretty
```

The manifest is JSON. Human docs are emitted as `files`; skills and optional
custom static fallback files are emitted as `assets`. Skills are optional: a
missing default `./skills` directory is skipped, while an explicitly supplied
missing `--skills <path>` is treated as a configuration error. The manifest
includes content and SHA-256 hashes, but it does not include server-owned target
collection or field names.

## Plan

```bash
pmdocs plan --source main-docs
pmdocs plan ./docs --source main-docs
```

Without `--existing`, local planning assumes an empty target and reports creates. Pass `--publish` when the push will publish, `--existing-assets` to compare assets, and `--route-base` when the docs set lives in a group or uses product-nested routes.

Local checks cannot render Markdown. For the server's plan against current Payload records and
its Markdown diagnostics (payload-markdown renderer findings, broken links and anchors), add the
endpoint and credentials:

```bash
pmdocs plan ./docs --source main-docs --endpoint "$DOCS_SYNC_ENDPOINT" \
  --key-id local-docs --private-key-env DOCS_SYNC_PRIVATE_KEY --strict
```

`--strict` exits 1 on any warning or error. See [Markdown diagnostics](/workflow/diagnostics).

The native `pmdocs` binary is the supported CLI for docs validation, planning,
key generation, and publishing. The npm package installs the Payload plugin and
runtime helpers only.

See [CLI reference](/reference/cli).
