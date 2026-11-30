import type { CollectionSlug, Payload } from 'payload'

import type { DocsOutline } from '../references/outline.js'

export type { DocsOutline as PayloadMarkdownDocsOutline } from '../references/outline.js'
export type {
  DocsOutlineEntry as PayloadMarkdownDocsOutlineEntry,
  DocsOutlineHeading as PayloadMarkdownDocsOutlineHeading,
} from '../references/outline.js'

export type PayloadMarkdownDocsFindArgs = Parameters<Payload['find']>[0]

export type PayloadMarkdownDocsReadPayload = Pick<Payload, 'find'>

export type PayloadMarkdownDocsRoutePathInput = string | string[]

export type PayloadMarkdownDocsCollectionSlugs = {
  docs?: CollectionSlug
  docsAssets?: CollectionSlug
  docsGroups?: CollectionSlug
  docsSets?: CollectionSlug
}

export type ResolvePayloadMarkdownDocsRouteOptions = {
  collections?: PayloadMarkdownDocsCollectionSlugs
  includeDrafts?: boolean
  markdownField?: string
  overrideAccess?: boolean
  /**
   * Route path to resolve. Accepts a normalized path string, a single dynamic
   * route segment, or a Next catch-all route segment array.
   */
  path?: PayloadMarkdownDocsRoutePathInput
  payload: PayloadMarkdownDocsReadPayload
  /**
   * Load what cross-page `:ref` and `:::index{scope="set"}` on the page need (the outlines of the
   * docs set's pages, and of other docs sets for references the set does not resolve). Loaded
   * only for a page that has either. Default `true`.
   */
  references?: boolean
  /**
   * @deprecated Use `path` instead. It accepts both string and string[] route
   * inputs.
   */
  slug?: string | string[]
}

export type PayloadMarkdownDocsDefaults = {
  sidebarMode?: 'auto' | 'hidden' | 'manual'
}

export type PayloadMarkdownDocsOverrides = {
  hideFromNav?: boolean
  navTitle?: string
}

export type PayloadMarkdownDocsHeroImage = {
  alt?: string
  height?: number
  id?: string
  relationTo?: string
  url: string
  width?: number
}

export type PayloadMarkdownDocsOpenGraphImage = {
  alt?: string
  height?: number
  id?: string
  relationTo?: string
  url: string
  width?: number
}

export type PayloadMarkdownDocsOpenGraph = {
  description?: string
  image?: PayloadMarkdownDocsOpenGraphImage
  title?: string
}

export type PayloadMarkdownDocsGroupPageMode = 'auto' | 'custom'

export type PayloadMarkdownDocsRouteMode = 'docs-root' | 'product-nested'

export type ResolvedPayloadMarkdownDocsSet = {
  defaults?: PayloadMarkdownDocsDefaults
  description?: string
  id: string
  navTitle?: string
  openGraph?: PayloadMarkdownDocsOpenGraph
  order: number
  productRoute: string
  routeBase: string
  routeMode: PayloadMarkdownDocsRouteMode
  slug?: string
  status?: 'draft' | 'published'
  title: string
}

export type ResolvedPayloadMarkdownDocsGroup = {
  description?: string
  id: string
  navTitle?: string
  order: number
  pageMode: PayloadMarkdownDocsGroupPageMode
  routePath: string
  slug?: string
  title: string
}

export type ResolvedPayloadMarkdownDocsRecord = {
  archived: boolean
  content?: string
  dependencies?: string[]
  depth: number
  description?: string
  docsSetId?: string
  heroImage?: PayloadMarkdownDocsHeroImage
  id: string
  navTitle?: string
  order: number
  /** Headings and reference entries the sync recorded (absent before the first sync that rendered the page). */
  outline?: DocsOutline
  overrides?: PayloadMarkdownDocsOverrides
  route: string
  sourceHash?: string
  sourcePath: string
  status?: 'draft' | 'published'
  title: string
}

export type PayloadMarkdownDocsSidebarItem = {
  children?: PayloadMarkdownDocsSidebarItem[]
  depth: number
  hidden?: boolean
  label: string
  order: number
  route?: string
  sourcePath: string
}

/** A page that references and set indexes can point to. */
export type PayloadMarkdownDocsReferencePage = {
  docsSetId?: string
  outline: DocsOutline
  route: string
  title?: string
}

/**
 * What a page's `:ref` and `:::index{scope="set"}` resolve against: the pages of its docs set
 * in navigation order (the page itself included), then pages of other docs sets that the
 * page's references may name.
 */
export type PayloadMarkdownDocsReferences = {
  pages: PayloadMarkdownDocsReferencePage[]
}

export type ResolvedPayloadMarkdownDocsRoute =
  | {
      childGroups: ResolvedPayloadMarkdownDocsGroup[]
      docsSets: ResolvedPayloadMarkdownDocsSet[]
      group: ResolvedPayloadMarkdownDocsGroup
      route: string
      type: 'docsGroupIndex'
    }
  | {
      doc: ResolvedPayloadMarkdownDocsRecord
      docsSet: ResolvedPayloadMarkdownDocsSet
      references?: PayloadMarkdownDocsReferences
      route: string
      sidebar: PayloadMarkdownDocsSidebarItem[]
      type: 'doc'
    }
  | {
      doc?: ResolvedPayloadMarkdownDocsRecord
      docsSet: ResolvedPayloadMarkdownDocsSet
      references?: PayloadMarkdownDocsReferences
      route: string
      sidebar: PayloadMarkdownDocsSidebarItem[]
      type: 'docsSetIndex'
    }

export type PayloadMarkdownDocsMetadataImage = {
  alt?: string
  height?: number
  url: string
  width?: number
}

export type PayloadMarkdownDocsMetadata = {
  description?: string
  openGraph?: {
    description?: string
    images?: PayloadMarkdownDocsMetadataImage[]
    title?: string
  }
  title?: string
  twitter?: {
    card?: 'summary' | 'summary_large_image'
    description?: string
    images?: PayloadMarkdownDocsMetadataImage[]
    title?: string
  }
}
