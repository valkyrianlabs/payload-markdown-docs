import type { Access, CollectionConfig } from 'payload'

import type { PayloadMarkdownPackageName } from './payloadMarkdown.js'

export type PayloadMarkdownDocsConfig = {
  /**
   * Access control for the plugin collections. By default only users of the Payload
   * admin user collection (`config.admin.user`) can manage docs, docs sets, groups,
   * assets, and sync access keys; sync runs and nonces are read-only.
   */
  access?: PayloadMarkdownDocsAccessConfig
  auth?: PayloadMarkdownDocsAuthConfig
  blocks?: DocsBlockInstallSelection
  collections?: PayloadMarkdownDocsCollectionsConfig
  enabled?: boolean
  endpoint?: PayloadMarkdownDocsEndpointConfig
  heroes?: DocsHeroInstallSelection
  pages?: PayloadMarkdownDocsPagesConfig
  /**
   * The payload-markdown package the app installed. Detected when omitted: from the component
   * paths `payloadMarkdown()` adds (list it before this plugin), else from node_modules, else
   * `payload-markdown`.
   */
  payloadMarkdownPackage?: PayloadMarkdownPackageName
  /**
   * Public, read-only JSON APIs for other sites. Disabled by default; see
   * `PayloadMarkdownDocsPublicApiConfig`.
   */
  publicApi?: PayloadMarkdownDocsPublicApiConfig
  routing?: PayloadMarkdownDocsRoutingConfig
  seo?: boolean
  sync?: PayloadMarkdownDocsSyncConfig
  target?: PayloadMarkdownDocsTargetConfig
}

export type PayloadMarkdownDocsEndpointConfig = {
  maxBodyBytes?: number
  path?: string
  /**
   * Use `X-Forwarded-Host` / `X-Forwarded-Proto` for public URLs in generated llms
   * files when no origin is configured (`serverURL` or NEXT_PUBLIC_SERVER_URL and
   * friends). Enable only behind a proxy that sets these headers. Default false.
   */
  trustForwardedHeaders?: boolean
}

export type PayloadMarkdownDocsPublicApiConfig = {
  /**
   * `GET /api/documentation/projects` and `GET /api/documentation/projects/:slug`: every
   * published docs set with its title, description, SEO metadata, canonical URLs, docs
   * group and technology stack. `true` enables it at the default path; `path` moves it
   * (relative to the Payload API route). Default false.
   */
  projects?: boolean | PayloadMarkdownDocsPublicApiEndpointConfig
}

export type PayloadMarkdownDocsPublicApiEndpointConfig = {
  enabled?: boolean
  path?: string
}

export type PayloadMarkdownDocsAuthConfig =
  | {
      ed25519?: boolean | PayloadMarkdownDocsAuthToggle
      githubOidc?: boolean | PayloadMarkdownDocsAuthToggle
    }
  | {
      mode: 'disabled'
    }

export type PayloadMarkdownDocsAuthToggle = {
  enabled?: boolean
}

export type PayloadMarkdownDocsAccessConfig = {
  /**
   * Decides who is a docs administrator for the plugin collections' default access.
   * Defaults to any logged-in user of the Payload admin user collection.
   */
  admin?: Access
}

export type PayloadMarkdownDocsCollectionConfig = {
  /**
   * Per-operation access overrides for a plugin-owned collection (docs, docsSets,
   * docsGroups, docsAssets, docsAccess, syncRuns, nonces). Replaces the default
   * admin-only rule for the listed operations.
   */
  access?: CollectionConfig['access']
  blocks?: DocsBlockInstallSelection
  enabled?: boolean
  heroes?: DocsHeroInstallSelection
  slug?: string
}

export type DocsMarketingBlockKey = 'docsCTA'

export type DocsBlockInstallSelection = boolean | Partial<Record<DocsMarketingBlockKey, boolean>>

export type DocsHeroInstallConfig = {
  enabled?: boolean
  fieldName?: string
  installIfMissing?: boolean
}

export type DocsHeroInstallSelection = boolean | DocsHeroInstallConfig

export type DocsCollectionInstallConfig = boolean | PayloadMarkdownDocsCollectionConfig

export type PayloadMarkdownDocsCollectionsConfig = {
  docs?: PayloadMarkdownDocsCollectionConfig
  docsAccess?: PayloadMarkdownDocsCollectionConfig
  docsAssets?: PayloadMarkdownDocsCollectionConfig
  docsGroups?: PayloadMarkdownDocsCollectionConfig
  docsSets?: PayloadMarkdownDocsCollectionConfig
  nonces?: PayloadMarkdownDocsCollectionConfig
  syncRuns?: PayloadMarkdownDocsCollectionConfig
} & Record<string, DocsCollectionInstallConfig | undefined>

export type PayloadMarkdownDocsPagesRoutingConfig = {
  allowBridgePages?: boolean
  bridgeField?: string
  collection?: string
  enabled?: boolean
  routeField?: string
}

export type PayloadMarkdownDocsRoutingConfig = {
  pages?: PayloadMarkdownDocsPagesRoutingConfig
}

export type PayloadMarkdownDocsPagesConfig = {
  heroes?: DocsHeroInstallSelection
}

export type PayloadMarkdownDocsTargetConfig = {
  enableDrafts?: boolean
  heroImage?: false | PayloadMarkdownDocsHeroImageConfig
  markdownField?: string
  slug?: string
  type?: 'docsCollection'
}

export type PayloadMarkdownDocsHeroImageConfig = {
  additionalMediaCollections?: string[]
}

export type PayloadMarkdownDocsSyncConfig = {
  allowHardDelete?: boolean
  allowPublish?: boolean
  allowWrites?: boolean
  /**
   * Apply asset creates/updates (skills, llms, static files) in syncs without
   * `--publish`. Defaults to false when the docs collection has drafts: assets have no
   * draft state, so a non-publish sync defers them to the next `--publish` sync.
   * Removals always apply.
   */
  applyAssetsOnDraftSync?: boolean
  /**
   * Record a sync-run audit row for dry-run requests. Defaults to true. Set to false
   * to keep the sync-runs collection to applied syncs only; dry runs still consume
   * their nonce for replay protection.
   */
  auditDryRuns?: boolean
  deleteBehavior?: 'archive' | 'delete' | 'draft' | 'ignore'
  /**
   * Renderer diagnostics and link/anchor checks at sync (on by default). The sync endpoint
   * renders the pages a sync creates or changes with payload-markdown's headless renderer,
   * returns what it reports, and stores it on the sync run. They never block a sync unless strict
   * checks apply (`pmdocs --strict`, or the docs set's "Strict Markdown checks"). `false` turns
   * them off; strict syncs are then rejected.
   */
  diagnostics?: false | PayloadMarkdownDocsSyncDiagnosticsConfig
  revalidate?: false | PayloadMarkdownDocsSyncRevalidateConfig
}

export type PayloadMarkdownDocsSyncDiagnosticsConfig = {
  /**
   * Accept `pmdocs --full-check` (`checks.full`) from GitHub OIDC pull-request tokens. Off by
   * default: a pull request could otherwise make every request render the whole docs set. The
   * request is answered as usual and the response lists `checks.full` under `ignored`.
   */
  allowFullCheckFromPullRequests?: boolean
  /**
   * Limits per sync request. Changed pages are rendered first; pages left when the budget runs
   * out are reported as unchecked (`pages.unchecked`), and under strict checks that fails the
   * sync. Diagnostics runs of one server process execute one at a time.
   */
  budget?: PayloadMarkdownDocsSyncDiagnosticsBudget
  /**
   * Renderer options your docs pages pass to `PayloadMarkdownDocsPage`, so sync checks see what
   * readers see. Plugin and collection defaults from `payloadMarkdown()` apply without this.
   */
  renderer?: PayloadMarkdownDocsRendererOptions
}

export type PayloadMarkdownDocsSyncRevalidateConfig = {
  paths?: boolean
  tags?: string[]
}

/**
 * payload-markdown renderer options forwarded to its `MarkdownRenderer` (docs pages) and to the
 * headless `renderMarkdown` (sync diagnostics). They are the same options payload-markdown
 * documents for `MarkdownRendererProps`; they are typed loosely here because the app may install
 * payload-markdown under either package name. Pass the same object to `PayloadMarkdownDocsPage`
 * and to `sync.diagnostics.renderer` so sync checks see what readers see.
 */
export type PayloadMarkdownDocsRendererOptions = {
  /** Code block options (`MarkdownRendererProps['code']`). */
  code?: Record<string, unknown>
  /** Highest-precedence render config layer (`MarkdownRendererProps['overrides']`). */
  overrides?: Record<string, unknown>
  /** Named colour palettes (`MarkdownRendererProps['palettes']`). */
  palettes?: unknown
  /**
   * Any other `MarkdownRendererProps` (for example `icons`, `colorScheme`, `className` or a
   * prop a later payload-markdown adds), forwarded as is. `markdown` is always the page's.
   * The named options above win over the same keys here.
   */
  rendererProps?: Record<string, unknown>
  /** Directive themes (`MarkdownRendererProps['themes']`). */
  themes?: Record<string, unknown>
}

export type PayloadMarkdownDocsSyncDiagnosticsBudget = {
  /** Most pages rendered per request (anchor lookups included). Default 500. */
  maxPages?: number
  /** Most time spent rendering per request, in milliseconds. Default 15000. */
  maxRenderMs?: number
}
