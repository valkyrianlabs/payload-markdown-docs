---
title: Formatting Reference
navTitle: Formatting
description: Markdown formatting expectations for synced docs packages.
order: 630
status: published
tags:
  - reference
  - formatting
---

# Formatting Reference

Docs are plain `.md` files that pass through `payload-markdown`.
Keep them readable in Git first; the renderer can enhance supported directives
without turning the source into MDX.

## Expected Shape

Each page should have:

- supported frontmatter
- one H1 that matches the page topic
- short sections with H2 and H3 headings
- root-relative internal links
- supported `payload-markdown` directives only when they add clarity

```md
---
title: Quick Start
navTitle: Quick Start
description: Run the default docs workflow.
order: 20
status: published
tags:
  - getting-started
---

# Quick Start

Introductory paragraph.

## Validate Local Docs

Run the validator before syncing.
```

## Links

Use root-relative docs links inside the docs set:

```md
[Publishing](/workflow/publishing)
```

Do not use relative links for internal docs pages:

`../workflow/publishing.md`

Do not hardcode production docs domains for internal navigation.

## Directives

Directives (`:::callout`, `:::steps`, `:::cards`, `::button`, tabs, columns, badges and the
rest), their attributes and theme names are defined by `payload-markdown`, not by this plugin,
and the list grows with each payload-markdown release. Use the payload-markdown agent skill
(`pmdocs install skill` installs it next to this plugin's skill) and its
`reference/directive-spec.json`, or `getDirectiveSpec()` from `payload-markdown/render`, as the
reference for what is supported. Do not invent directive names, attributes, themes or MDX
components.

Keep blank lines around nested directive content, and start directives at the beginning of a
top-level line (not inside list items).

## Checks At Sync

Every sync renders the pages it creates or changes with payload-markdown and reports what the
renderer finds (unknown themes, unclosed or malformed directives, code languages that are not
loaded), plus links that go nowhere (`broken_link`) and `#fragments` that match no heading on the
target page (`broken_anchor`). `pmdocs plan --endpoint ...` and `pmdocs push` print them as
`path:line:col severity code message`. They do not block a sync unless strict checks apply. See
[Markdown diagnostics](/workflow/diagnostics).

## What Not To Add

- `.mdx` files
- arbitrary YAML frontmatter objects
- inline frontmatter arrays such as `tags: [api, sync]`
- HTML scripts, iframes, or client-side widgets
- one Payload Page per Markdown file
- hidden docs files as a substitute for clean navigation metadata
- links to generated Payload Admin records as if they were public docs routes

## Agent Skills

Agent skill files are not human docs pages. Keep them under `/skills` or in the
project-local agent install directory, and keep `/docs` focused on rendered
Markdown documentation.
