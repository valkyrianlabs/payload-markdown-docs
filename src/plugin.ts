import type { Config, Plugin } from 'payload'

import type { DocsCollectionAccessProfile } from './collections/access.js'
import type { DocsCollectionRole } from './payload/agentGuard.js'
import type { PayloadMarkdownDocsConfig } from './types.js'

import { withDocsCollectionAccess } from './collections/access.js'
import {
  createDocsAccessCollection,
  createDocsAssetsCollection,
  createDocsCollection,
  createDocsGroupsCollection,
  createDocsSetsCollection,
  createNoncesCollection,
  createSyncRunsCollection,
} from './collections/index.js'
import {
  DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
  DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
  DEFAULT_DOCS_COLLECTION_SLUG,
  DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
  DEFAULT_DOCS_SETS_COLLECTION_SLUG,
  DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
  DEFAULT_DOCS_SYNC_NONCES_COLLECTION_SLUG,
  DEFAULT_DOCS_SYNC_RUNS_COLLECTION_SLUG,
  DEFAULT_MARKDOWN_FIELD_NAME,
  DEFAULT_MAX_BODY_BYTES,
  DEFAULT_MEDIA_COLLECTION_SLUG,
  DEFAULT_PAGES_BRIDGE_FIELD,
  DEFAULT_PAGES_COLLECTION_SLUG,
  DEFAULT_PAGES_ROUTE_FIELD,
} from './constants.js'
import {
  createDocsAssetsEndpoints,
  createDocsProjectsEndpoints,
  createSyncEndpoint,
  DEFAULT_DOCS_PROJECTS_ENDPOINT_PATH,
} from './endpoints/index.js'
import { installDocsMarketingBlocks } from './install/blocks.js'
import { installDocsHeroFields } from './install/heroes.js'
import { withDocsAgentGuard } from './payload/agentGuard.js'
import { createDocsGroupsRouteHooks, createDocsSetsRouteHooks } from './payload/docsRouteHooks.js'
import { resolveDocsMarketingBlocksAfterRead } from './payload/index.js'
import { resolvePayloadMarkdownPackage } from './payloadMarkdown.js'

type ResolvedCollectionOptions = {
  docsAccessCollectionSlug: string
  docsAccessEnabled: boolean
  docsAssetsCollectionSlug: string
  docsAssetsEnabled: boolean
  docsCollectionSlug: string
  docsEnabled: boolean
  docsGroupsCollectionSlug: string
  docsGroupsEnabled: boolean
  docsSetsCollectionSlug: string
  docsSetsEnabled: boolean
  enableDrafts: boolean
  heroImageMediaCollectionSlugs?: string[]
  markdownFieldName: string
  noncesCollectionSlug: string
  noncesEnabled: boolean
  syncRunsCollectionSlug: string
  syncRunsEnabled: boolean
}

const normalizeEndpointPath = (path: string): string => {
  const normalized = `/${path.trim()}`.replace(/\/+/g, '/')

  return normalized.length > 1 ? normalized.replace(/\/+$/g, '') : normalized
}

const resolveHeroImageMediaCollectionSlugs = (
  pluginOptions: PayloadMarkdownDocsConfig,
): string[] | undefined => {
  if (pluginOptions.target?.heroImage === false) {
    return undefined
  }

  const additionalMediaCollections =
    typeof pluginOptions.target?.heroImage === 'object'
      ? (pluginOptions.target.heroImage.additionalMediaCollections ?? [])
      : []

  return [
    ...new Set([
      DEFAULT_MEDIA_COLLECTION_SLUG,
      ...additionalMediaCollections.map((slug) => slug.trim()).filter(Boolean),
    ]),
  ]
}

/**
 * Upload relationships to collections the app does not define make Payload config
 * sanitization throw (`InvalidFieldRelationship`). Apps without a `media` collection
 * get the docs-set SEO meta image and docs hero image fields omitted instead (X-17).
 * Apps that define the collections get an unchanged config.
 */
const omitMissingUploadCollections = ({
  existingSlugs,
  heroImageMediaCollectionSlugs,
}: {
  existingSlugs: Set<string>
  heroImageMediaCollectionSlugs?: string[]
}): {
  heroImageMediaCollectionSlugs?: string[]
  missing: string[]
  seoUploadCollectionSlug?: string
} => {
  const missing = new Set<string>()
  const seoUploadCollectionSlug = existingSlugs.has(DEFAULT_MEDIA_COLLECTION_SLUG)
    ? DEFAULT_MEDIA_COLLECTION_SLUG
    : undefined

  if (!seoUploadCollectionSlug) {
    missing.add(DEFAULT_MEDIA_COLLECTION_SLUG)
  }

  const availableHeroSlugs = heroImageMediaCollectionSlugs?.filter((slug) => {
    if (existingSlugs.has(slug)) {
      return true
    }

    missing.add(slug)

    return false
  })

  return {
    heroImageMediaCollectionSlugs: availableHeroSlugs,
    missing: [...missing],
    seoUploadCollectionSlug,
  }
}

const resolveCollectionOptions = (
  pluginOptions: PayloadMarkdownDocsConfig,
): ResolvedCollectionOptions => {
  if (pluginOptions.target?.type !== undefined && pluginOptions.target.type !== 'docsCollection') {
    throw new Error(
      'payloadMarkdownDocs: target.type only supports "docsCollection". existingCollection is not supported.',
    )
  }

  const docsSlugFromTarget = pluginOptions.target?.slug
  const docsSlugFromCollections = pluginOptions.collections?.docs?.slug

  if (
    docsSlugFromTarget &&
    docsSlugFromCollections &&
    docsSlugFromTarget !== docsSlugFromCollections
  ) {
    throw new Error(
      'payloadMarkdownDocs: target.slug and collections.docs.slug must match when both are provided.',
    )
  }

  return {
    docsAccessCollectionSlug:
      pluginOptions.collections?.docsAccess?.slug ?? DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
    docsAccessEnabled: pluginOptions.collections?.docsAccess?.enabled !== false,
    docsAssetsCollectionSlug:
      pluginOptions.collections?.docsAssets?.slug ?? DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
    docsAssetsEnabled: pluginOptions.collections?.docsAssets?.enabled !== false,
    docsCollectionSlug:
      docsSlugFromTarget ?? docsSlugFromCollections ?? DEFAULT_DOCS_COLLECTION_SLUG,
    docsEnabled: pluginOptions.collections?.docs?.enabled !== false,
    docsGroupsCollectionSlug:
      pluginOptions.collections?.docsGroups?.slug ?? DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
    docsGroupsEnabled: pluginOptions.collections?.docsGroups?.enabled !== false,
    docsSetsCollectionSlug:
      pluginOptions.collections?.docsSets?.slug ?? DEFAULT_DOCS_SETS_COLLECTION_SLUG,
    docsSetsEnabled: pluginOptions.collections?.docsSets?.enabled !== false,
    enableDrafts: pluginOptions.target?.enableDrafts === true,
    heroImageMediaCollectionSlugs: resolveHeroImageMediaCollectionSlugs(pluginOptions),
    markdownFieldName: pluginOptions.target?.markdownField ?? DEFAULT_MARKDOWN_FIELD_NAME,
    noncesCollectionSlug:
      pluginOptions.collections?.nonces?.slug ?? DEFAULT_DOCS_SYNC_NONCES_COLLECTION_SLUG,
    noncesEnabled: pluginOptions.collections?.nonces?.enabled !== false,
    syncRunsCollectionSlug:
      pluginOptions.collections?.syncRuns?.slug ?? DEFAULT_DOCS_SYNC_RUNS_COLLECTION_SLUG,
    syncRunsEnabled: pluginOptions.collections?.syncRuns?.enabled !== false,
  }
}

const assertCollectionOptionCompatibility = ({
  docsGroupsEnabled,
  docsSetsEnabled,
}: ResolvedCollectionOptions) => {
  if (docsSetsEnabled && !docsGroupsEnabled) {
    throw new Error(
      'payloadMarkdownDocs: collections.docsSets requires collections.docsGroups to be enabled.',
    )
  }
}

const assertNoCollectionSlugConflicts = (
  incomingConfig: Config,
  collectionSlugsToAdd: string[],
) => {
  const duplicateRequestedSlug = collectionSlugsToAdd.find(
    (slug, index) => collectionSlugsToAdd.indexOf(slug) !== index,
  )

  if (duplicateRequestedSlug) {
    throw new Error(
      `payloadMarkdownDocs: collection slug "${duplicateRequestedSlug}" is configured more than once.`,
    )
  }

  const existingCollectionSlugs = new Set(
    incomingConfig.collections?.map((collection) => collection.slug) ?? [],
  )

  const conflictingSlug = collectionSlugsToAdd.find((slug) => existingCollectionSlugs.has(slug))

  if (conflictingSlug) {
    throw new Error(
      `payloadMarkdownDocs: collection slug "${conflictingSlug}" already exists in the Payload config.`,
    )
  }
}

const addDocsMarketingAfterReadHooks = ({
  collections,
  collectionSlugs,
  docsAssetsCollectionSlug,
  docsCollectionSlug,
  docsSetsCollectionSlug,
}: {
  collections: NonNullable<Config['collections']>
  collectionSlugs: string[]
  docsAssetsCollectionSlug: string
  docsCollectionSlug: string
  docsSetsCollectionSlug: string
}): NonNullable<Config['collections']> => {
  if (collectionSlugs.length === 0) {
    return collections
  }

  const installedSlugs = new Set(collectionSlugs)

  return collections.map((collection) => {
    if (!installedSlugs.has(collection.slug)) {
      return collection
    }

    return {
      ...collection,
      hooks: {
        ...collection.hooks,
        afterRead: [
          ...(collection.hooks?.afterRead ?? []),
          resolveDocsMarketingBlocksAfterRead({
            docsAssetsCollectionSlug,
            docsCollectionSlug,
            docsSetsCollectionSlug,
          }),
        ],
      },
    }
  })
}

export const payloadMarkdownDocs =
  (pluginOptions: PayloadMarkdownDocsConfig = {}): Plugin =>
  (incomingConfig: Config): Config => {
    if (pluginOptions.enabled === false) {
      return incomingConfig
    }

    const {
      docsAccessCollectionSlug,
      docsAccessEnabled,
      docsAssetsCollectionSlug,
      docsAssetsEnabled,
      docsCollectionSlug,
      docsEnabled,
      docsGroupsCollectionSlug,
      docsGroupsEnabled,
      docsSetsCollectionSlug,
      docsSetsEnabled,
      enableDrafts,
      heroImageMediaCollectionSlugs,
      markdownFieldName,
      noncesCollectionSlug,
      noncesEnabled,
      syncRunsCollectionSlug,
      syncRunsEnabled,
    } = resolveCollectionOptions(pluginOptions)
    assertCollectionOptionCompatibility({
      docsAccessCollectionSlug,
      docsAccessEnabled,
      docsAssetsCollectionSlug,
      docsAssetsEnabled,
      docsCollectionSlug,
      docsEnabled,
      docsGroupsCollectionSlug,
      docsGroupsEnabled,
      docsSetsCollectionSlug,
      docsSetsEnabled,
      enableDrafts,
      heroImageMediaCollectionSlugs,
      markdownFieldName,
      noncesCollectionSlug,
      noncesEnabled,
      syncRunsCollectionSlug,
      syncRunsEnabled,
    })
    const endpointPath = normalizeEndpointPath(
      pluginOptions.endpoint?.path ?? DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
    )
    const projectsApiConfig = pluginOptions.publicApi?.projects
    const projectsApi = {
      enabled:
        projectsApiConfig === true ||
        (typeof projectsApiConfig === 'object' && projectsApiConfig.enabled !== false),
      path: normalizeEndpointPath(
        (typeof projectsApiConfig === 'object' ? projectsApiConfig.path : undefined) ??
          DEFAULT_DOCS_PROJECTS_ENDPOINT_PATH,
      ),
    }

    const collectionSlugsToAdd = [
      ...(docsGroupsEnabled ? [docsGroupsCollectionSlug] : []),
      ...(docsSetsEnabled ? [docsSetsCollectionSlug] : []),
      ...(docsAccessEnabled ? [docsAccessCollectionSlug] : []),
      ...(docsAssetsEnabled ? [docsAssetsCollectionSlug] : []),
      ...(docsEnabled ? [docsCollectionSlug] : []),
      ...(syncRunsEnabled ? [syncRunsCollectionSlug] : []),
      ...(noncesEnabled ? [noncesCollectionSlug] : []),
    ]

    assertNoCollectionSlugConflicts(incomingConfig, collectionSlugsToAdd)

    const uploadCollections = omitMissingUploadCollections({
      existingSlugs: new Set(
        (incomingConfig.collections ?? []).map((collection) => collection.slug),
      ),
      heroImageMediaCollectionSlugs,
    })

    if (uploadCollections.missing.length > 0) {
      // eslint-disable-next-line no-console
      console.warn(
        `payloadMarkdownDocs: upload collection(s) ${uploadCollections.missing
          .map((slug) => `"${slug}"`)
          .join(', ')} not found; omitting the docs-set SEO meta image, docs hero image, and installed hero/block media fields that would reference them. Add a "${DEFAULT_MEDIA_COLLECTION_SLUG}" upload collection to enable them.`,
      )
    }

    // Docs set routes are derived from sets and groups; these hooks rewrite stored docs
    // routes when they change and expire the nav and docs caches.
    const routeHooksOptions = {
      docsAssetsCollectionSlug: docsAssetsEnabled ? docsAssetsCollectionSlug : undefined,
      docsCollectionSlug: docsEnabled ? docsCollectionSlug : undefined,
      docsGroupsCollectionSlug,
      docsSetsCollectionSlug,
      revalidate: pluginOptions.sync?.revalidate,
    }
    const docsSetsRouteHooks = createDocsSetsRouteHooks(routeHooksOptions)
    const docsGroupsRouteHooks = createDocsGroupsRouteHooks(routeHooksOptions)

    const addedCollections = [
      ...(docsGroupsEnabled
        ? [
            createDocsGroupsCollection({
              slug: docsGroupsCollectionSlug,
              // Group hooks read docs sets, so they need the docs sets collection.
              hooks: docsSetsEnabled
                ? {
                    afterChange: [docsGroupsRouteHooks.afterChange],
                    afterDelete: [docsGroupsRouteHooks.afterDelete],
                    beforeDelete: [docsGroupsRouteHooks.beforeDelete],
                  }
                : undefined,
            }),
          ]
        : []),
      ...(docsSetsEnabled
        ? [
            createDocsSetsCollection({
              slug: docsSetsCollectionSlug,
              docsCollectionSlug: docsEnabled ? docsCollectionSlug : undefined,
              docsGroupsCollectionSlug,
              hooks: {
                afterChange: [docsSetsRouteHooks.afterChange],
                afterDelete: [docsSetsRouteHooks.afterDelete],
                beforeChange: [docsSetsRouteHooks.beforeChange],
              },
              seoEnabled: pluginOptions.seo !== false,
              seoUploadCollectionSlug: uploadCollections.seoUploadCollectionSlug,
            }),
          ]
        : []),
      ...(docsAccessEnabled
        ? [
            createDocsAccessCollection({
              slug: docsAccessCollectionSlug,
              docsSetsCollectionSlug: docsSetsEnabled ? docsSetsCollectionSlug : undefined,
            }),
          ]
        : []),
      ...(docsAssetsEnabled
        ? [
            createDocsAssetsCollection({
              slug: docsAssetsCollectionSlug,
              docsSetsCollectionSlug: docsSetsEnabled ? docsSetsCollectionSlug : undefined,
              syncRunsCollectionSlug: syncRunsEnabled ? syncRunsCollectionSlug : undefined,
            }),
          ]
        : []),
      ...(docsEnabled
        ? [
            createDocsCollection({
              slug: docsCollectionSlug,
              docsSetsCollectionSlug: docsSetsEnabled ? docsSetsCollectionSlug : undefined,
              enableDrafts,
              heroImageMediaCollectionSlugs: uploadCollections.heroImageMediaCollectionSlugs,
              markdownFieldName,
              payloadMarkdownPackage: resolvePayloadMarkdownPackage(
                incomingConfig,
                pluginOptions.payloadMarkdownPackage,
              ),
              syncRunsCollectionSlug: syncRunsEnabled ? syncRunsCollectionSlug : undefined,
            }),
          ]
        : []),
      ...(syncRunsEnabled
        ? [
            createSyncRunsCollection({
              slug: syncRunsCollectionSlug,
            }),
          ]
        : []),
      ...(noncesEnabled
        ? [
            createNoncesCollection({
              slug: noncesCollectionSlug,
              syncRunsCollectionSlug: syncRunsEnabled ? syncRunsCollectionSlug : undefined,
            }),
          ]
        : []),
    ]

    const accessProfiles: Record<
      string,
      { key: DocsCollectionRole; profile: DocsCollectionAccessProfile }
    > = {
      [docsAccessCollectionSlug]: { key: 'docsAccess', profile: 'admin' },
      [docsAssetsCollectionSlug]: { key: 'docsAssets', profile: 'admin' },
      [docsCollectionSlug]: { key: 'docs', profile: 'admin' },
      [docsGroupsCollectionSlug]: { key: 'docsGroups', profile: 'admin' },
      [docsSetsCollectionSlug]: { key: 'docsSets', profile: 'admin' },
      [noncesCollectionSlug]: { key: 'nonces', profile: 'audit' },
      [syncRunsCollectionSlug]: { key: 'syncRuns', profile: 'audit' },
    }
    const addedCollectionsWithAccess = addedCollections.map((collection) => {
      const accessProfile = accessProfiles[collection.slug]

      if (!accessProfile) {
        return collection
      }

      const collectionOptions = pluginOptions.collections?.[accessProfile.key]

      return withDocsAgentGuard({
        collection: withDocsCollectionAccess({
          admin: pluginOptions.access?.admin,
          collection,
          overrides:
            typeof collectionOptions === 'object' && collectionOptions !== null
              ? collectionOptions.access
              : undefined,
          profile: accessProfile.profile,
        }),
        markdownFieldName,
        role: accessProfile.key,
      })
    })

    const marketingBlocksInstall = installDocsMarketingBlocks({
      collectionConfigs: pluginOptions.collections,
      collections: incomingConfig.collections ?? [],
      globalSelection: pluginOptions.blocks,
      missingUploadCollections: new Set(uploadCollections.missing),
    })
    const docsHeroInstall = installDocsHeroFields({
      collectionConfigs: pluginOptions.collections,
      collections: marketingBlocksInstall.collections,
      defaultPagesCollectionSlug: pluginOptions.routing?.pages?.collection ?? DEFAULT_PAGES_COLLECTION_SLUG,
      globalSelection: pluginOptions.heroes,
      missingUploadCollections: new Set(uploadCollections.missing),
      pagesSelection: pluginOptions.pages?.heroes,
    })
    const incomingCollections = addDocsMarketingAfterReadHooks({
      collections: docsHeroInstall.collections,
      collectionSlugs: [
        ...marketingBlocksInstall.installedCollectionSlugs,
        ...docsHeroInstall.installedCollectionSlugs,
      ],
      docsAssetsCollectionSlug,
      docsCollectionSlug,
      docsSetsCollectionSlug,
    })

    return {
      ...incomingConfig,
      collections: [...incomingCollections, ...addedCollectionsWithAccess],
      endpoints: [
        ...(incomingConfig.endpoints ?? []),
        createSyncEndpoint({
          allowHardDelete: pluginOptions.sync?.allowHardDelete,
          allowPublish: pluginOptions.sync?.allowPublish,
          allowWrites: pluginOptions.sync?.allowWrites,
          applyAssetsOnDraftSync: pluginOptions.sync?.applyAssetsOnDraftSync,
          auditDryRuns: pluginOptions.sync?.auditDryRuns,
          auth: pluginOptions.auth,
          deleteBehavior: pluginOptions.sync?.deleteBehavior,
          diagnostics: pluginOptions.sync?.diagnostics,
          docsAccessCollectionSlug,
          docsAccessEnabled,
          docsAssetsCollectionSlug,
          docsAssetsEnabled,
          docsCollectionSlug,
          docsEnabled,
          docsEnableDrafts: enableDrafts,
          docsGroupsCollectionSlug,
          docsSetsCollectionSlug,
          docsSetsEnabled,
          endpointPath,
          markdownFieldName,
          maxBodyBytes: pluginOptions.endpoint?.maxBodyBytes ?? DEFAULT_MAX_BODY_BYTES,
          noncesCollectionSlug,
          noncesEnabled,
          revalidate: pluginOptions.sync?.revalidate,
          routing: {
            pages: {
              allowBridgePages: pluginOptions.routing?.pages?.allowBridgePages ?? true,
              bridgeField: pluginOptions.routing?.pages?.bridgeField ?? DEFAULT_PAGES_BRIDGE_FIELD,
              collection: pluginOptions.routing?.pages?.collection ?? DEFAULT_PAGES_COLLECTION_SLUG,
              enabled: pluginOptions.routing?.pages?.enabled === true,
              routeField: pluginOptions.routing?.pages?.routeField ?? DEFAULT_PAGES_ROUTE_FIELD,
            },
          },
          syncRunsCollectionSlug,
          syncRunsEnabled,
        }),
        ...(docsSetsEnabled && projectsApi.enabled
          ? createDocsProjectsEndpoints({
              docsGroupsCollectionSlug,
              docsSetsCollectionSlug,
              path: projectsApi.path,
              trustForwardedHeaders: pluginOptions.endpoint?.trustForwardedHeaders === true,
            })
          : []),
        ...createDocsAssetsEndpoints({
          docsAssetsCollectionSlug,
          docsAssetsEnabled,
          docsCollectionSlug,
          docsEnabled,
          docsGroupsCollectionSlug,
          docsSetsCollectionSlug,
          docsSetsEnabled,
          markdownFieldName,
          trustForwardedHeaders: pluginOptions.endpoint?.trustForwardedHeaders === true,
        }),
      ],
    }
  }
