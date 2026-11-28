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
# Synced assets larger than 40,000 characters

A synced asset (a skill file, for example) larger than 40,000 characters passed validation and
then failed the whole sync when it was applied, with "Sync apply failed" and nothing written.
The limit was Payload's default for the field that stores asset content, far below the 500 KB a
file may have. Assets up to the manifest limits are stored now. No database change is needed.
