import type {
  DocsSetManagerData,
  DocsSetManagerDiagnostics,
  DocsSetManagerDocItem,
  DocsSetManagerPayloadOperations,
  DocsSetManagerWarning,
  RawDocsGroupRecord,
  RawDocsRecord,
  RawDocsSetRecord,
} from './docsSetManagerTypes.js'

import {
  DEFAULT_DOCS_COLLECTION_SLUG,
  DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
  DEFAULT_DOCS_SETS_COLLECTION_SLUG,
} from '../constants.js'
import { getDocsRecordLifecycleStatus } from '../payload/visibility.js'
import { indexDocsGroupsById, resolveDocsSetRoutes } from '../routing/docsSetRoutes.js'
import { getRecordId, getRelationshipId, isRecord } from '../shared/records.js'

const normalizeAdminRoute = (adminRoute = '/admin'): string => {
  const trimmed = adminRoute.trim()

  if (!trimmed || trimmed === '/') {
    return '/admin'
  }

  return `/${trimmed}`.replace(/\/+/g, '/').replace(/\/+$/g, '')
}

export const getGeneratedDocAdminURL = ({
  id,
  adminRoute,
  docsCollectionSlug,
}: {
  adminRoute?: string
  docsCollectionSlug: string
  id: string
}): string =>
  `${normalizeAdminRoute(adminRoute)}/collections/${docsCollectionSlug}/${encodeURIComponent(id)}`

const hasText = (value: null | string | undefined): value is string =>
  typeof value === 'string' && value.trim().length > 0

const getOverrideSummary = (overrides: RawDocsRecord['overrides']): string[] => {
  if (!overrides || !isRecord(overrides)) {
    return []
  }

  const summary: string[] = []

  if (hasText(overrides.navTitle)) {
    summary.push('Nav title override')
  }

  if (overrides.hideFromNav === true) {
    summary.push('Hidden from nav')
  }

  return summary
}

const getDocStatus = (doc: RawDocsRecord): DocsSetManagerDocItem['status'] =>
  getDocsRecordLifecycleStatus(doc)

const getSourcePathSegments = (sourcePath: string): string[] => {
  const withoutExtension = sourcePath.replace(/\.md$/i, '')
  const segments = withoutExtension.split('/').filter(Boolean)

  if (segments.at(-1)?.toLowerCase() === 'index') {
    return segments.slice(0, -1)
  }

  return segments
}

const getDocsSetRouteBase = ({
  docsGroups,
  docsSet,
}: {
  docsGroups: RawDocsGroupRecord[]
  docsSet: RawDocsSetRecord
}): string =>
  resolveDocsSetRoutes({
    doc: docsSet,
    groupsById: indexDocsGroupsById(docsGroups),
  })?.routeBase ?? ''

const titleCaseSegment = (segment: string): string =>
  segment
    .split(/[-_]+/)
    .filter(Boolean)
    .map((part) => `${part.charAt(0).toUpperCase()}${part.slice(1)}`)
    .join(' ')

const compareDocItems = (first: DocsSetManagerDocItem, second: DocsSetManagerDocItem): number => {
  if (first.order !== second.order) {
    return first.order - second.order
  }

  if (first.sourcePath !== second.sourcePath) {
    return first.sourcePath.localeCompare(second.sourcePath)
  }

  return first.route.localeCompare(second.route)
}

const getOrCreateFolder = ({
  items,
  order,
  segment,
  sourcePath,
}: {
  items: DocsSetManagerDocItem[]
  order: number
  segment: string
  sourcePath: string
}): DocsSetManagerDocItem => {
  const existing = items.find((item) => item.kind === 'folder' && item.sourcePath === sourcePath)

  if (existing) {
    existing.order = Math.min(existing.order, order)
    return existing
  }

  const folder: DocsSetManagerDocItem = {
    id: `folder:${sourcePath}`,
    children: [],
    kind: 'folder',
    order,
    overrideSummary: [],
    route: '',
    sourcePath,
    status: 'synced',
    title: titleCaseSegment(segment),
  }

  items.push(folder)

  return folder
}

const insertIntoTree = ({
  item,
  tree,
}: {
  item: DocsSetManagerDocItem
  tree: DocsSetManagerDocItem[]
}) => {
  const segments = getSourcePathSegments(item.sourcePath)

  if (segments.length <= 1) {
    tree.push(item)
    return
  }

  let currentItems = tree

  for (const [index, segment] of segments.slice(0, -1).entries()) {
    const sourcePath = segments.slice(0, index + 1).join('/')
    const folder = getOrCreateFolder({
      items: currentItems,
      order: item.order,
      segment,
      sourcePath,
    })

    folder.children ??= []
    currentItems = folder.children
  }

  currentItems.push(item)
}

const sortTree = (items: DocsSetManagerDocItem[]) => {
  items.sort(compareDocItems)

  for (const item of items) {
    if (item.children) {
      sortTree(item.children)
    }
  }
}

const toDocItem = ({
  adminRoute,
  doc,
  docsCollectionSlug,
  index,
  warnings,
}: {
  adminRoute?: string
  doc: RawDocsRecord
  docsCollectionSlug: string
  index: number
  warnings: DocsSetManagerWarning[]
}): DocsSetManagerDocItem => {
  const id = getRecordId(doc) ?? `unknown-${index}`
  const route = hasText(doc.route) ? doc.route : ''
  const sourcePath = hasText(doc.sourcePath) ? doc.sourcePath : `missing-source-path-${id}`
  const title = hasText(doc.title) ? doc.title : sourcePath
  const status = getDocStatus(doc)
  const overrideSummary = getOverrideSummary(doc.overrides)

  if (!hasText(doc.route)) {
    warnings.push({
      docId: id,
      message: 'Generated doc is missing a route.',
      sourcePath,
    })
  }

  if (!hasText(doc.sourcePath)) {
    warnings.push({
      docId: id,
      message: 'Generated doc is missing a source path.',
    })
  }

  if (!hasText(doc.title)) {
    warnings.push({
      docId: id,
      message: 'Generated doc is missing a title.',
      sourcePath,
    })
  }

  return {
    id,
    ...(adminRoute
      ? {
          adminURL: getGeneratedDocAdminURL({
            id,
            adminRoute,
            docsCollectionSlug,
          }),
        }
      : {}),
    archived: status === 'archived',
    draft: status === 'draft',
    hiddenFromNav: doc.overrides?.hideFromNav === true,
    kind: 'doc',
    order: typeof doc.order === 'number' ? doc.order : 0,
    overrideSummary,
    published: status === 'published',
    route,
    sourcePath,
    status,
    title,
  }
}

const count = (value: unknown): number =>
  typeof value === 'number' && Number.isFinite(value) && value >= 0 ? value : 0

/** The stored `sync.diagnostics` summary, defensively (it is JSON written by the sync endpoint). */
export const toManagerDiagnostics = (value: unknown): DocsSetManagerDiagnostics | undefined => {
  if (!isRecord(value) || !isRecord(value.counts)) {
    return undefined
  }

  const pages = isRecord(value.pages) ? value.pages : {}
  const counts = {
    error: count(value.counts.error),
    info: count(value.counts.info),
    warning: count(value.counts.warning),
  }

  return {
    ...(typeof value.checkedAt === 'string' ? { checkedAt: value.checkedAt } : {}),
    counts,
    items: (Array.isArray(value.items) ? value.items : []).flatMap((item) =>
      isRecord(item) && typeof item.message === 'string'
        ? [
            {
              ...(typeof item.code === 'string' ? { code: item.code } : {}),
              ...(typeof item.column === 'number' ? { column: item.column } : {}),
              ...(typeof item.line === 'number' ? { line: item.line } : {}),
              message: item.message,
              ...(typeof item.path === 'string' ? { path: item.path } : {}),
              severity: typeof item.severity === 'string' ? item.severity : 'warning',
              source: typeof item.source === 'string' ? item.source : 'render',
            },
          ]
        : [],
    ),
    pages: { checked: count(pages.checked), total: count(pages.total), unchecked: count(pages.unchecked) },
    scope: typeof value.scope === 'string' ? value.scope : 'changed',
    status: typeof value.status === 'string' ? value.status : 'checked',
    strict: value.strict === true,
    ...(typeof value.syncRunId === 'string' ? { syncRunId: value.syncRunId } : {}),
    total: typeof value.total === 'number' ? value.total : counts.error + counts.info + counts.warning,
  }
}

export const buildDocsSetManagerData = ({
  adminRoute,
  docs,
  docsCollectionSlug = DEFAULT_DOCS_COLLECTION_SLUG,
  docsGroups = [],
  docsSet,
}: {
  adminRoute?: string
  docs: RawDocsRecord[]
  docsCollectionSlug?: string
  docsGroups?: RawDocsGroupRecord[]
  docsSet: RawDocsSetRecord
}): DocsSetManagerData => {
  const warnings: DocsSetManagerWarning[] = []
  const docsSetId = getRecordId(docsSet) ?? 'unknown'
  const sortedDocs = docs
    .map((doc, index) =>
      toDocItem({
        adminRoute,
        doc,
        docsCollectionSlug,
        index,
        warnings,
      }),
    )
    .sort(compareDocItems)
  const tree: DocsSetManagerDocItem[] = []

  for (const item of sortedDocs) {
    insertIntoTree({
      item,
      tree,
    })
  }

  sortTree(tree)

  return {
    docs: sortedDocs,
    docsSet: {
      id: docsSetId,
      slug: docsSet.slug ?? '',
      routeBase: getDocsSetRouteBase({
        docsGroups,
        docsSet,
      }),
      title: docsSet.title ?? docsSetId,
    },
    summary: {
      archived: sortedDocs.filter((doc) => doc.archived).length,
      drafts: sortedDocs.filter((doc) => doc.draft).length,
      hiddenFromNav: sortedDocs.filter((doc) => doc.hiddenFromNav).length,
      published: sortedDocs.filter((doc) => doc.published).length,
      total: sortedDocs.length,
      withOverrides: sortedDocs.filter((doc) => doc.overrideSummary.length > 0).length,
    },
    sync: docsSet.sync
      ? {
          ...(toManagerDiagnostics(docsSet.sync.diagnostics)
            ? { diagnostics: toManagerDiagnostics(docsSet.sync.diagnostics) }
            : {}),
          lastStatus: docsSet.sync.lastStatus ?? undefined,
          lastSyncedAt: docsSet.sync.lastSyncedAt ?? undefined,
        }
      : undefined,
    tree,
    warnings,
  }
}

export const isDocsRecordForDocsSet = ({
  doc,
  docsSetId,
}: {
  doc: RawDocsRecord
  docsSetId: string
}): boolean => {
  const docDocsSetId = getRelationshipId(doc.docsSet)

  return docDocsSetId === docsSetId
}

export const getDocsSetManagerData = async ({
  adminRoute,
  docsCollectionSlug = DEFAULT_DOCS_COLLECTION_SLUG,
  docsGroupsCollectionSlug = DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
  docsSetId,
  docsSetsCollectionSlug = DEFAULT_DOCS_SETS_COLLECTION_SLUG,
  overrideAccess = true,
  payload,
}: {
  adminRoute?: string
  docsCollectionSlug?: string
  docsGroupsCollectionSlug?: string
  docsSetId: string
  docsSetsCollectionSlug?: string
  overrideAccess?: boolean
  payload: DocsSetManagerPayloadOperations
}): Promise<DocsSetManagerData> => {
  const docsSet = (await payload.findByID({
    id: docsSetId,
    collection: docsSetsCollectionSlug,
    depth: 0,
    overrideAccess,
  })) as RawDocsSetRecord

  const docsResult = await payload.find({
    collection: docsCollectionSlug,
    depth: 0,
    limit: 1000,
    overrideAccess,
    where: {
      docsSet: {
        equals: docsSetId,
      },
    },
  })
  const docsGroupsResult = await payload.find({
    collection: docsGroupsCollectionSlug,
    depth: 0,
    limit: 1000,
    overrideAccess,
  })
  const docs = docsResult.docs
    .filter(isRecord)
    .map((doc) => doc as RawDocsRecord)
    .filter((doc) =>
      isDocsRecordForDocsSet({
        doc,
        docsSetId,
      }),
    )

  return buildDocsSetManagerData({
    adminRoute,
    docs,
    docsCollectionSlug,
    docsGroups: docsGroupsResult.docs.filter(isRecord).map((group) => group as RawDocsGroupRecord),
    docsSet,
  })
}
