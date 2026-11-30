export { findIndexBlocks, findInlineRoles, parseDirectiveAttributes, parseIndexMarker } from './markdown.js'
export type { DirectiveAttributes, IndexBlock, IndexMarker, InlineRole } from './markdown.js'
export {
  type DocsReferenceMatch,
  type DocsReferencePage,
  matchDocsReference,
  matchOnPage,
  scoreReferenceEntry,
  toResolvedReference,
} from './match.js'
export {
  BUILT_IN_DOCS_KINDS,
  DOCS_OUTLINE_VERSION,
  type DocsOutline,
  type DocsOutlineEntry,
  type DocsOutlineHeading,
  type DocsOutlineKinds,
  docsOutlineKindsFromSpec,
  inlineMarkdownToText,
  parseDocsOutline,
  sameDocsOutline,
  toDocsOutline,
} from './outline.js'
export {
  expandSetIndexes,
  hasSetIndex,
  renderSetIndexMarkdown,
  selectSetIndexGroups,
  stripIndexScopes,
} from './setIndex.js'
export { referencesToMarkdown } from './text.js'
