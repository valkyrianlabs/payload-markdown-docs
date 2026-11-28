import type { DocsFrontmatter } from './frontmatter.js'
import type { DocsProjectMetadata } from './project.js'

import { sha256Hex } from './hash.js'

export type DocsSyncMode = 'dry-run' | 'sync'

export type DocsDeleteBehavior = 'archive' | 'delete' | 'draft' | 'ignore'

export type DocsManifestSource = {
  branch?: string
  commit?: string
  id: string
  repository?: string
}

export type DocsManifestFile = {
  content: string
  path: string
  sha256?: string
}

export type DocsManifestAssetKind = 'llms' | 'llms-full' | 'skill' | 'static'

export type DocsManifestAsset = {
  content: string
  contentType: string
  kind: DocsManifestAssetKind
  path: string
  route?: string
  sha256?: string
}

/**
 * Optional sync checks a client asks for (`pmdocs --strict`, `--full-check`). Absent means the
 * docs set's own settings apply; older servers ignore the key.
 */
export type DocsManifestChecks = {
  /** Render every page, not only the pages this sync creates or changes. */
  full?: boolean
  /** Fail on warning-or-worse diagnostics: a dry run reports failure, a sync is rejected. */
  strict?: boolean
}

export type DocsManifest = {
  assets?: DocsManifestAsset[]
  checks?: DocsManifestChecks
  deleteBehavior?: DocsDeleteBehavior
  files: DocsManifestFile[]
  mode?: DocsSyncMode
  /** Optional project metadata from `docs/stack.toml`; absent leaves it unchanged. */
  project?: DocsProjectMetadata
  publish?: boolean
  source: DocsManifestSource
  /**
   * 1, or 2 for requests that require strict checks (`checks.strict: true`): servers that
   * predate sync diagnostics reject version 2 before doing anything, so a strict sync can never
   * be applied unchecked.
   */
  version: 1 | 2
}

export type ValidatedDocsManifestFile = {
  /** Source lines before `content` (frontmatter); renderer line N is file line N + this. */
  bodyLineOffset?: number
  content: string
  frontmatter: DocsFrontmatter
  path: string
  route: string
  sha256: string
  title: string
}

export type ValidatedDocsManifestAsset = {
  content: string
  contentType: string
  kind: DocsManifestAssetKind
  path: string
  route?: string
  sha256: string
}

export type ValidatedDocsManifest = {
  assets: ValidatedDocsManifestAsset[]
  /** Normalized `checks`; both false when the manifest has none. */
  checks: Required<DocsManifestChecks>
  deleteBehavior: DocsDeleteBehavior
  files: ValidatedDocsManifestFile[]
  mode: DocsSyncMode
  project?: DocsProjectMetadata
  publish: boolean
  source: DocsManifestSource
  version: 1 | 2
}

export type DocsManifestInputFile = {
  content: string
  path: string
}

export type DocsManifestInputAsset = {
  content: string
  contentType: string
  kind: DocsManifestAssetKind
  path: string
  route?: string
}

export const buildDocsManifest = ({
  assets = [],
  branch,
  commit,
  deleteBehavior,
  files,
  mode,
  publish,
  repository,
  sourceId,
}: {
  assets?: DocsManifestInputAsset[]
  branch?: string
  commit?: string
  deleteBehavior?: DocsDeleteBehavior
  files: DocsManifestInputFile[]
  mode?: DocsSyncMode
  publish?: boolean
  repository?: string
  sourceId: string
}): DocsManifest => ({
  assets: assets.map((asset) => ({
    ...asset,
    sha256: sha256Hex(asset.content),
  })),
  deleteBehavior,
  files: files.map((file) => ({
    ...file,
    sha256: sha256Hex(file.content),
  })),
  mode,
  publish,
  source: {
    id: sourceId,
    branch,
    commit,
    repository,
  },
  version: 1,
})
