import type { DocsGroupsById } from '../routing/docsSetRoutes.js'
import type { DocsSetRouteMode } from '../routing/index.js'
import type { PayloadMarkdownDocsAuthToggle } from '../types.js'

import { indexDocsGroupsById, resolveDocsSetRoutes } from '../routing/docsSetRoutes.js'
import { isRouteDescendant, normalizeRoutePath } from '../routing/index.js'
import {
  getRawRecordId,
  getString,
  isRecord,
} from '../shared/records.js'
import { PAYLOAD_MARKDOWN_DOCS_SYNC_CONTEXT_KEY } from './docsSetProject.js'
import { isPublicDocsSetRecord } from './visibility.js'

export type DocsSetPayloadOperations = {
  db?: {
    updateOne?: (args: {
      collection: string
      data: Record<string, unknown>
      id: number | string
      req?: unknown
    }) => Promise<unknown>
  }
  find: (args: {
    collection: string
    depth?: number
    draft?: boolean
    limit?: number
    overrideAccess?: boolean
    pagination?: boolean
    req?: unknown
    sort?: string
    where?: unknown
  }) => Promise<{
    docs: unknown[]
  }>
  update?: (args: {
    collection: string
    context?: Record<string, unknown>
    data: Record<string, unknown>
    draft?: boolean
    id: string
    overrideAccess?: boolean
    req?: unknown
  }) => Promise<Record<string, unknown>>
}

export type PayloadRecordId = number | string

export type ResolvedDocsSet = {
  advancedSecurity?: {
    allowedWorkflowRefs: string[]
    enabled: boolean
  }
  allowPullRequests: boolean
  /** Accept `refs/tags/*` OIDC refs. Missing (pre-existing records) means true. */
  allowTagRefs: boolean
  branch: string
  description?: string
  groupId?: string
  groupPageMode?: 'auto' | 'custom'
  groupRoutePath?: string
  id: PayloadRecordId
  productRoute: string
  /** OIDC repository binding; empty = any repository trusted in Access. */
  repositories: string[]
  routeBase: string
  routeMode: DocsSetRouteMode
  slug: string
  /** Strict Markdown checks: syncs with warning-or-worse diagnostics are rejected. */
  strictChecks?: boolean
  title: string
}

const getGroupPageMode = (doc: Record<string, unknown> | undefined): 'auto' | 'custom' =>
  doc?.pageMode === 'custom' ? 'custom' : 'auto'

const getStringArray = (value: unknown): string[] => {
  if (!Array.isArray(value)) {
    return []
  }

  return value.flatMap((item) => {
    if (typeof item === 'string' && item.trim() !== '') {
      return [item.trim()]
    }

    if (isRecord(item)) {
      const nestedValue = getString(item.value)

      return nestedValue ? [nestedValue] : []
    }

    return []
  })
}

const authToggleEnabled = (
  toggle: boolean | PayloadMarkdownDocsAuthToggle | undefined,
  defaultValue: boolean,
): boolean => {
  if (toggle === undefined) {
    return defaultValue
  }

  if (typeof toggle === 'boolean') {
    return toggle
  }

  return toggle.enabled !== false
}

export const isGitHubOidcAuthEnabled = (
  auth: { githubOidc?: boolean | PayloadMarkdownDocsAuthToggle; mode?: 'disabled' } | undefined,
): boolean => auth?.mode !== 'disabled' && authToggleEnabled(auth?.githubOidc, false)

export const isEd25519AuthEnabled = (
  auth: { ed25519?: boolean | PayloadMarkdownDocsAuthToggle; mode?: 'disabled' } | undefined,
): boolean => auth?.mode !== 'disabled' && authToggleEnabled(auth?.ed25519, false)

/**
 * Records sync bookkeeping on the docs set without publishing admin work in progress
 * (DOCS-11).
 *
 * Payload's update merges onto the latest version, so `update({ draft: false })` on a
 * docs set with an unpublished admin draft publishes that draft. Bookkeeping is
 * therefore written to the main record only (no new version, `_status` untouched).
 * The one exception is a `--publish` sync of a docs set that has never been published:
 * publishing it is what makes the synced docs reachable, as before.
 */
export const updateDocsSetAfterSync = async ({
  collectionSlug,
  diagnostics,
  docsSetId,
  now,
  payload,
  project,
  publish,
  req,
}: {
  collectionSlug: string
  /** Diagnostics summary of this sync (`sync.diagnostics`); the previous one stays when absent. */
  diagnostics?: Record<string, unknown>
  docsSetId: PayloadRecordId
  now: Date
  payload: DocsSetPayloadOperations
  /** Project metadata fields (`stack`, `title`, `description`) and `sync.project*` values. */
  project?: { data: Record<string, unknown>; syncFields: Record<string, unknown> }
  publish: boolean
  req?: unknown
}): Promise<void> => {
  const mainRecord = await findDocsSetMainRecord({ collectionSlug, docsSetId, payload, req })
  const mainSync = isRecord(mainRecord?.sync) ? mainRecord.sync : {}
  const sync = {
    diagnostics: diagnostics ?? mainSync.diagnostics ?? null,
    lastStatus: 'success',
    lastSyncedAt: now.toISOString(),
    // Written whole: some adapters replace the group rather than merging into it.
    projectDescription: mainSync.projectDescription ?? null,
    projectTitle: mainSync.projectTitle ?? null,
    ...project?.syncFields,
  }
  const data = { ...project?.data, sync }
  const isPublished = isRecord(mainRecord) && mainRecord._status === 'published'

  if (publish && !isPublished) {
    await payload.update?.({
      id: String(docsSetId),
      collection: collectionSlug,
      // The project metadata guard lets the sync's own values through.
      context: { [PAYLOAD_MARKDOWN_DOCS_SYNC_CONTEXT_KEY]: true },
      data: {
        ...data,
        _status: 'published',
      },
      draft: false,
      overrideAccess: true,
      req,
    })

    return
  }

  if (typeof payload.db?.updateOne === 'function') {
    await payload.db.updateOne({
      id: docsSetId,
      collection: collectionSlug,
      data,
      req,
    })
  }
}

/** The docs set's main record (never a draft version), or undefined when it is missing. */
export const findDocsSetMainRecord = async ({
  collectionSlug,
  docsSetId,
  payload,
  req,
}: {
  collectionSlug: string
  docsSetId: PayloadRecordId
  payload: DocsSetPayloadOperations
  req?: unknown
}): Promise<Record<string, unknown> | undefined> => {
  const doc = (
    await payload.find({
      collection: collectionSlug,
      depth: 0,
      draft: false,
      limit: 1,
      overrideAccess: true,
      req,
      where: {
        id: {
          equals: docsSetId,
        },
      },
    })
  ).docs[0]

  return isRecord(doc) ? doc : undefined
}

const toResolvedDocsSet = ({
  doc,
  groupsById,
}: {
  doc: unknown
  groupsById: DocsGroupsById
}): ResolvedDocsSet | undefined => {
  if (!isRecord(doc)) {
    return undefined
  }

  const id = getRawRecordId(doc)
  const routes = resolveDocsSetRoutes({ doc, groupsById })

  if (!id || !routes) {
    return undefined
  }

  const { slug, groupId, groupRoutePath, productRoute, routeBase, routeMode } = routes
  const advancedSecurity = isRecord(doc.advancedSecurity) ? doc.advancedSecurity : undefined
  const advancedSecurityEnabled = advancedSecurity?.enabled === true

  return {
    id,
    ...(advancedSecurityEnabled
      ? {
          advancedSecurity: {
            allowedWorkflowRefs: getStringArray(advancedSecurity.allowedWorkflowRefs),
            enabled: true,
          },
        }
      : {}),
    slug,
    allowPullRequests: doc.allowPullRequests === true,
    allowTagRefs: doc.allowTagRefs !== false,
    branch: getString(doc.branch) ?? 'main',
    description: getString(doc.description),
    groupId,
    groupPageMode: groupRoutePath && groupId ? getGroupPageMode(groupsById.get(groupId)) : undefined,
    groupRoutePath,
    productRoute,
    repositories: getStringArray(doc.repositories),
    routeBase,
    routeMode,
    ...(doc.strictChecks === true ? { strictChecks: true } : {}),
    title: getString(doc.title) ?? slug,
  }
}

const getGroupsById = async ({
  collectionSlug,
  payload,
}: {
  collectionSlug: string
  payload: DocsSetPayloadOperations
}): Promise<DocsGroupsById> => {
  const result = await payload.find({
    collection: collectionSlug,
    depth: 0,
    overrideAccess: true,
    pagination: false,
  })

  return indexDocsGroupsById(result.docs)
}

type DocsSetQuery = {
  collectionSlug: string
  docsGroupsCollectionSlug: string
  payload: DocsSetPayloadOperations
}

/**
 * The single docs-set resolver for server-side readers (sync, llms, assets): loads docs
 * sets and groups, optionally keeps public records only, and resolves routes through
 * routing/docsSetRoutes.
 */
const findResolvedDocsSets = async ({
  collectionSlug,
  docsGroupsCollectionSlug,
  find,
  payload,
  publicOnly,
}: {
  find: { draft: boolean; limit?: number; where?: unknown }
  publicOnly: boolean
} & DocsSetQuery): Promise<ResolvedDocsSet[]> => {
  const [result, groupsById] = await Promise.all([
    payload.find({
      collection: collectionSlug,
      depth: 0,
      overrideAccess: true,
      ...(find.limit === undefined ? { pagination: false } : { limit: find.limit }),
      draft: find.draft,
      ...(find.where === undefined ? {} : { where: find.where }),
    }),
    getGroupsById({
      collectionSlug: docsGroupsCollectionSlug,
      payload,
    }),
  ])

  return result.docs.flatMap((doc) => {
    const docsSet =
      !publicOnly || isPublicDocsSetRecord(doc) ? toResolvedDocsSet({ doc, groupsById }) : undefined

    return docsSet ? [docsSet] : []
  })
}

/** Published docs sets (the list every public surface serves). */
const findPublicDocsSets = (query: DocsSetQuery): Promise<ResolvedDocsSet[]> =>
  findResolvedDocsSets({
    ...query,
    find: { draft: false },
    publicOnly: true,
  })

/** Sync source lookup: the docs set (draft or published) whose slug is the source id. */
export const findDocsSetBySlug = async ({
  slug,
  includeDrafts = false,
  ...query
}: {
  includeDrafts?: boolean
  slug: string
} & DocsSetQuery): Promise<ResolvedDocsSet | undefined> =>
  (
    await findResolvedDocsSets({
      ...query,
      find: {
        draft: includeDrafts,
        limit: 1,
        where: {
          slug: {
            equals: slug,
          },
        },
      },
      publicOnly: false,
    })
  )[0]

/** The published docs set whose docs route or product route is the longest prefix of `route`. */
export const findDocsSetByRoutePrefix = async ({
  route,
  ...query
}: {
  route: string
} & DocsSetQuery): Promise<ResolvedDocsSet | undefined> => {
  const normalizedRoute = normalizeRoutePath(route)

  return (await findPublicDocsSets(query))
    .flatMap((docsSet) => {
      const matchedRoutePrefix =
        docsSet.routeBase === normalizedRoute ||
        isRouteDescendant(docsSet.routeBase, normalizedRoute)
          ? docsSet.routeBase
          : docsSet.productRoute === normalizedRoute ||
              isRouteDescendant(docsSet.productRoute, normalizedRoute)
            ? docsSet.productRoute
            : undefined

      return matchedRoutePrefix
        ? [
            {
              docsSet,
              matchedRoutePrefix,
            },
          ]
        : []
    })
    .sort((first, second) => second.matchedRoutePrefix.length - first.matchedRoutePrefix.length)[0]
    ?.docsSet
}

/** Published docs sets sorted by docs route. */
export const findAllDocsSets = async (query: DocsSetQuery): Promise<ResolvedDocsSet[]> =>
  (await findPublicDocsSets(query)).sort((first, second) =>
    first.routeBase.localeCompare(second.routeBase),
  )
