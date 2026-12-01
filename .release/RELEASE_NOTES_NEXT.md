<!--
vl-release staged release notes: the user-facing story of the NEXT release.
Maintained continuously while working; `vlr prepare` promotes it into the release notes
history (and the GitHub release) and resets this file to this template.

Format: the first line is "# <release title>" WITHOUT a version number (vlr adds it).
Everything after the title is the Markdown release body. Describe the resulting behavior
for users and operators; keep it representative of what actually ships.

Parallel changes: add a file per change to .release/notes.d/ (and .release/changelog.d/)
instead of editing this file; `vlr prepare` appends them below this body. The title here
is still required; the body may then be empty.
-->
# Docs pages defer to a host layout's own breadcrumbs and previous / next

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
