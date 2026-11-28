import type { CollectionConfig, Field } from 'payload'

import { MetaDescriptionField, MetaImageField, MetaTitleField } from '@payloadcms/plugin-seo/fields'
import { slugField } from 'payload'

import { DOCS_GLOBALS_ADMIN_GROUP, DOCS_SET_MANAGER_COMPONENT } from '../constants.js'
import { createDocsSetProjectGuard, readManualTitleDescription } from '../payload/docsSetProject.js'
import { populatePublishedAt } from '../payload/populatePublishedAt.js'

export type CreateDocsSetsCollectionOptions = {
  docsCollectionSlug?: string
  docsGroupsCollectionSlug: string
  /** Extra hooks (route rewrite and cache revalidation, see payload/docsRouteHooks). */
  hooks?: Pick<NonNullable<CollectionConfig['hooks']>, 'afterChange' | 'afterDelete' | 'beforeChange'>
  seoEnabled: boolean
  /** Upload collection for the SEO meta image; omitted when the app has none. */
  seoUploadCollectionSlug?: string
  slug: string
}

const createSEOField = (uploadsCollection: string | undefined): Field => ({
  name: 'meta',
  type: 'group',
  fields: [
    MetaTitleField({}),
    MetaDescriptionField({}),
    // Without an upload collection the meta image field cannot be created (X-17).
    ...(uploadsCollection
      ? [
          MetaImageField({
            relationTo: uploadsCollection,
          }),
        ]
      : []),
  ],
  label: 'SEO',
})

export const createDocsSetsCollection = ({
  slug,
  docsCollectionSlug,
  docsGroupsCollectionSlug,
  hooks,
  seoEnabled,
  seoUploadCollectionSlug,
}: CreateDocsSetsCollectionOptions): CollectionConfig => ({
  slug,
  admin: {
    defaultColumns: ['title', 'slug', 'branch', 'updatedAt'],
    group: DOCS_GLOBALS_ADMIN_GROUP,
    useAsTitle: 'title',
  },
  fields: [
    slugField(),
    {
      name: 'group',
      type: 'relationship',
      admin: {
        position: 'sidebar',
      },
      relationTo: docsGroupsCollectionSlug,
    },
    {
      name: 'routeMode',
      type: 'select',
      admin: {
        description:
          'docs-root serves docs at the docs set route. product-nested serves docs under /docs so the parent route can be used as a product page.',
        position: 'sidebar',
      },
      defaultValue: 'docs-root',
      options: [
        {
          label: 'Docs root',
          value: 'docs-root',
        },
        {
          label: 'Product nested',
          value: 'product-nested',
        },
      ],
    },
    {
      name: 'branch',
      type: 'text',
      admin: {
        description:
          'Git branch allowed to publish this docs set. The full Git ref is handled internally.',
        position: 'sidebar',
      },
      defaultValue: 'main',
    },
    {
      name: 'allowPullRequests',
      type: 'checkbox',
      admin: {
        description: 'Allow GitHub pull request events to dry-run or publish this docs set.',
        position: 'sidebar',
      },
      defaultValue: false,
    },
    {
      name: 'publishedAt',
      type: 'date',
      admin: {
        position: 'sidebar',
      },
    },
    {
      type: 'tabs',
      tabs: [
        {
          fields: [
            // No defaultValue: a database default would mark docs sets that predate this field
            // as agent-owned. The project guard stores false for new docs sets instead.
            {
              name: 'manualTitleDescription',
              type: 'checkbox',
              admin: {
                description:
                  'When off, the title and description come from [project] in docs/stack.toml on every sync (when the file sets them). Docs sets created before this option existed start with it on.',
              },
              hooks: {
                afterRead: [readManualTitleDescription],
              },
              label: 'Manually manage title/desc',
            },
            {
              name: 'title',
              type: 'text',
              required: true,
            },
            {
              name: 'description',
              type: 'textarea',
            },
            {
              name: 'stack',
              type: 'json',
              admin: {
                description:
                  'Technology stack synced from docs/stack.toml by pmdocs. Edit the file in the repository, not this field.',
                readOnly: true,
              },
              label: 'Technology stack',
            },
          ],
          label: 'Content',
        },
        ...(seoEnabled
          ? [
              {
                fields: [createSEOField(seoUploadCollectionSlug)],
                label: 'SEO',
              },
            ]
          : []),
        {
          fields: [
            {
              name: 'repositories',
              type: 'array',
              admin: {
                description:
                  'GitHub OIDC only: repositories allowed to publish this docs set (owner/repo, or repo under the trusted owner). Leave empty to accept any repository trusted in Access.',
              },
              fields: [
                {
                  name: 'value',
                  type: 'text',
                  required: true,
                },
              ],
              label: 'Allowed repositories',
            },
            {
              name: 'allowTagRefs',
              type: 'checkbox',
              admin: {
                description:
                  'GitHub OIDC only: accept any refs/tags/* ref (for example release-triggered publishing) in addition to the docs set branch. Turn off to accept only the branch.',
              },
              defaultValue: true,
              label: 'Allow tag refs',
            },
            {
              name: 'advancedSecurity',
              type: 'group',
              admin: {
                description:
                  'Optional workflow lock-down. Leave disabled to allow any workflow from a trusted GitHub owner/repository and branch.',
              },
              fields: [
                {
                  name: 'enabled',
                  type: 'checkbox',
                  admin: {
                    description:
                      'When enabled, only the workflow refs listed below can publish this docs set.',
                  },
                  defaultValue: false,
                },
                {
                  name: 'allowedWorkflowRefs',
                  type: 'array',
                  admin: {
                    condition: (_data, siblingData) => siblingData?.enabled === true,
                    description:
                      'Exact GitHub workflow refs, for example owner/repo/.github/workflows/publish-docs.yml@refs/heads/main.',
                  },
                  fields: [
                    {
                      name: 'value',
                      type: 'text',
                      required: true,
                    },
                  ],
                  validate: (value, { siblingData }) => {
                    const advancedSecurityData =
                      typeof siblingData === 'object' && siblingData !== null
                        ? (siblingData as { enabled?: unknown })
                        : undefined

                    if (
                      advancedSecurityData?.enabled === true &&
                      (!Array.isArray(value) || value.length === 0)
                    ) {
                      return 'Add at least one workflow ref or disable advanced security.'
                    }

                    return true
                  },
                },
              ],
            },
          ],
          label: 'Security',
        },
        {
          fields: [
            {
              name: 'strictChecks',
              type: 'checkbox',
              admin: {
                description:
                  'Reject syncs whose pages have payload-markdown warnings or errors, or broken links or anchors. Every page is checked on each sync. Dry runs (pmdocs plan) report the failure. pmdocs --strict asks for the same on a single sync.',
              },
              defaultValue: false,
              label: 'Strict Markdown checks',
            },
            {
              name: 'sync',
              type: 'group',
              admin: {
                description: 'Latest successful docs set sync status.',
              },
              fields: [
                {
                  name: 'lastSyncedAt',
                  type: 'date',
                },
                {
                  name: 'lastStatus',
                  type: 'select',
                  options: ['failed', 'pending', 'success'],
                },
                {
                  name: 'diagnostics',
                  type: 'json',
                  admin: {
                    description:
                      'Diagnostics of the last applied sync: counts, how many pages it checked, and the first items. The sync run has every item.',
                    readOnly: true,
                  },
                },
                {
                  name: 'projectTitle',
                  type: 'text',
                  admin: {
                    description: 'Title from docs/stack.toml at the last sync.',
                    readOnly: true,
                  },
                },
                {
                  name: 'projectDescription',
                  type: 'textarea',
                  admin: {
                    description: 'Description from docs/stack.toml at the last sync.',
                    readOnly: true,
                  },
                },
              ],
            },
            ...(docsCollectionSlug
              ? [
                  {
                    name: 'docsSetManager',
                    type: 'ui' as const,
                    admin: {
                      components: {
                        Field: DOCS_SET_MANAGER_COMPONENT,
                      },
                      custom: {
                        docsCollectionSlug,
                        docsGroupsCollectionSlug,
                        docsSetsCollectionSlug: slug,
                      },
                    },
                  },
                ]
              : []),
          ],
          label: 'Sync',
        },
      ],
    },
  ],
  hooks: {
    afterChange: hooks?.afterChange ?? [],
    afterDelete: hooks?.afterDelete ?? [],
    beforeChange: [
      populatePublishedAt,
      createDocsSetProjectGuard({ collectionSlug: slug }),
      ...(hooks?.beforeChange ?? []),
    ],
  },
  labels: {
    plural: 'Sets',
    singular: 'Set',
  },
  versions: {
    drafts: true,
  },
})
