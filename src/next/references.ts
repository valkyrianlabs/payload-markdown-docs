/**
 * Cross-page references for docs pages: which outlines a page's `:ref` and
 * `:::index{scope="set"}` need (loaded by the route adapter, only for pages that have either),
 * and the `resolve.ref` and Markdown the page renders with.
 */
import type {
  PayloadMarkdownDocsCollectionSlugs,
  PayloadMarkdownDocsReadPayload,
  PayloadMarkdownDocsReferencePage,
  PayloadMarkdownDocsReferences,
  PayloadMarkdownDocsSidebarItem,
  ResolvedPayloadMarkdownDocsRecord,
  ResolvedPayloadMarkdownDocsRoute,
  ResolvedPayloadMarkdownDocsSet,
} from './types.js'

import { DEFAULT_DOCS_COLLECTION_SLUG, DEFAULT_MARKDOWN_FIELD_NAME } from '../constants.js'
import { findInlineRoles } from '../references/markdown.js'
import { matchDocsReference, matchOnPage, toResolvedReference } from '../references/match.js'
import { inlineMarkdownToText } from '../references/outline.js'
import { expandSetIndexes, hasSetIndex } from '../references/setIndex.js'
import { flattenPayloadMarkdownDocsSidebar } from './chrome.js'
import { isVisibleDocsRecord, toResolvedDocsRecord } from './records.js'

const REFERENCE_DOC_SELECT = {
  _status: true,
  docsSet: true,
  navTitle: true,
  order: true,
  outline: true,
  route: true,
  sourcePath: true,
  sync: true,
  title: true,
} as const

/** `:ref` targets of a page as payload-markdown computes them (approximately: for prefetching only). */
const referenceTargets = (markdown: string): string[] =>
  findInlineRoles(markdown, ['ref']).map((role) =>
    inlineMarkdownToText(role.attributes.to?.trim() ? role.attributes.to : role.label),
  )

const toReferencePage = (record: ResolvedPayloadMarkdownDocsRecord): PayloadMarkdownDocsReferencePage | undefined =>
  record.outline
    ? {
        ...(record.docsSetId ? { docsSetId: record.docsSetId } : {}),
        outline: record.outline,
        route: record.route,
        title: record.navTitle ?? record.title,
      }
    : undefined

const findReferenceRecords = async ({
  collection,
  includeDrafts,
  markdownField,
  overrideAccess,
  payload,
  where,
}: {
  collection: string
  includeDrafts: boolean
  markdownField: string
  overrideAccess: boolean
  payload: PayloadMarkdownDocsReadPayload
  where: Record<string, unknown>
}): Promise<ResolvedPayloadMarkdownDocsRecord[]> => {
  const result = await payload.find({
    collection,
    depth: 0,
    draft: includeDrafts,
    limit: 5000,
    overrideAccess,
    select: REFERENCE_DOC_SELECT,
    where,
  } as Parameters<PayloadMarkdownDocsReadPayload['find']>[0])

  return result.docs.flatMap((doc) => {
    const record = toResolvedDocsRecord({ doc, markdownField })

    return record && isVisibleDocsRecord({ includeDrafts, record }) ? [record] : []
  })
}

/**
 * The outlines a page's references and set indexes need, or undefined when it has neither.
 * Own docs set: every page with an outline, in sidebar order (pages hidden from the sidebar
 * after it). Other docs sets: only pages that answer a reference the own set does not.
 */
export const loadPayloadMarkdownDocsReferences = async ({
  collections,
  doc,
  docsSet,
  includeDrafts = false,
  markdownField = DEFAULT_MARKDOWN_FIELD_NAME,
  otherDocsSetIds = [],
  overrideAccess = true,
  payload,
  sidebar,
}: {
  collections?: PayloadMarkdownDocsCollectionSlugs
  doc?: ResolvedPayloadMarkdownDocsRecord
  docsSet: ResolvedPayloadMarkdownDocsSet
  includeDrafts?: boolean
  markdownField?: string
  /** Visible docs sets other than `docsSet`, for references across sets. */
  otherDocsSetIds?: string[]
  overrideAccess?: boolean
  payload: PayloadMarkdownDocsReadPayload
  sidebar: PayloadMarkdownDocsSidebarItem[]
}): Promise<PayloadMarkdownDocsReferences | undefined> => {
  const content = doc?.content

  if (!content || (!content.includes(':ref[') && !content.includes(':::index'))) {
    return undefined
  }

  const targets = content.includes(':ref[') ? referenceTargets(content) : []

  if (targets.length === 0 && !hasSetIndex(content)) {
    return undefined
  }

  const collection = collections?.docs ?? DEFAULT_DOCS_COLLECTION_SLUG
  const navOrder = new Map(flattenPayloadMarkdownDocsSidebar(sidebar).map((item, index) => [item.route, index]))
  const own = (
    await findReferenceRecords({
      collection,
      includeDrafts,
      markdownField,
      overrideAccess,
      payload,
      where: { docsSet: { equals: docsSet.id } },
    })
  )
    .sort(
      (first, second) =>
        (navOrder.get(first.route) ?? Number.MAX_SAFE_INTEGER) - (navOrder.get(second.route) ?? Number.MAX_SAFE_INTEGER) ||
        first.order - second.order ||
        first.sourcePath.localeCompare(second.sourcePath),
    )
    .flatMap((record) => {
      const page = toReferencePage({ ...record, docsSetId: docsSet.id })

      return page ? [page] : []
    })
  const current = own.find((page) => page.route === doc.route) ?? (doc.outline ? { docsSetId: docsSet.id, outline: doc.outline, route: doc.route } : undefined)
  const open = targets.filter(
    (target) =>
      !target.startsWith('#') &&
      !(current && matchOnPage(target, current)) &&
      !matchDocsReference({ currentRoute: doc.route, docsSetId: docsSet.id, pages: own, target }),
  )

  if (open.length === 0 || otherDocsSetIds.length === 0) {
    return { pages: own }
  }

  const setOrder = new Map(otherDocsSetIds.map((id, index) => [id, index]))
  const foreign = (
    await findReferenceRecords({
      collection,
      includeDrafts,
      markdownField,
      overrideAccess,
      payload,
      where: { docsSet: { in: otherDocsSetIds } },
    })
  )
    .flatMap((record) => {
      const page = record.docsSetId && setOrder.has(record.docsSetId) ? toReferencePage(record) : undefined

      return page && page.outline.entries.length > 0 ? [page] : []
    })
    .sort(
      (first, second) =>
        (setOrder.get(first.docsSetId ?? '') ?? 0) - (setOrder.get(second.docsSetId ?? '') ?? 0) ||
        first.route.localeCompare(second.route),
    )
  // Keep only the pages that answer an open reference: a page's data stays small.
  const needed = new Set(
    open.flatMap((target) => {
      const match = matchDocsReference({ currentRoute: doc.route, docsSetId: docsSet.id, pages: foreign, target })

      return match ? [match.page.route] : []
    }),
  )

  return { pages: [...own, ...foreign.filter((page) => needed.has(page.route))] }
}

type ResolvedDocsPage = Extract<ResolvedPayloadMarkdownDocsRoute, { type: 'doc' | 'docsSetIndex' }>

/** `resolve.ref` for a docs page: its docs set's other pages, then other docs sets. */
export const createPayloadMarkdownDocsRefResolver = (
  resolved: ResolvedDocsPage,
): ((target: string) => { href: string; title?: string } | undefined) => {
  const pages = resolved.references?.pages ?? []

  return (target) =>
    toResolvedReference(
      matchDocsReference({ currentRoute: resolved.doc?.route ?? resolved.route, docsSetId: resolved.docsSet.id, pages, target }),
    )
}

/** The page's Markdown with `:::index{scope="set"}` blocks expanded from the docs set's outlines. */
export const expandPayloadMarkdownDocsSetIndexes = (resolved: ResolvedDocsPage, markdown: string): string => {
  const pages = (resolved.references?.pages ?? []).filter((page) => page.docsSetId === resolved.docsSet.id)
  const route = resolved.doc?.route ?? resolved.route
  const withCurrent =
    resolved.doc?.outline && !pages.some((page) => page.route === route)
      ? [...pages, { docsSetId: resolved.docsSet.id, outline: resolved.doc.outline, route, title: resolved.doc.navTitle ?? resolved.doc.title }]
      : pages

  return expandSetIndexes({ currentRoute: route, markdown, pages: withCurrent })
}
