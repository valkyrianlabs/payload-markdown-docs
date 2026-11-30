import type { Config, PayloadRequest } from 'payload'

import { generateKeyPairSync, randomUUID, sign } from 'node:crypto'
import { beforeEach, describe, expect, it, vi } from 'vitest'

import {
  DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
  DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
  DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
  DEFAULT_DOCS_SETS_COLLECTION_SLUG,
  DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
  MANAGED_BY,
} from '../constants.js'
import { payloadMarkdownDocs } from '../plugin.js'
import {
  buildCanonicalSigningString,
  getCanonicalPathFromRequestUrl,
  toBase64Url,
} from '../security/index.js'
import { resetGitHubOidcKeyCaches } from '../security/jwks.js'
import { buildDocsManifest, sha256Hex } from '../sync/index.js'
import { createSyncEndpoint } from './index.js'

const cacheMocks = vi.hoisted(() => ({
  revalidatePath: vi.fn(),
  revalidateTag: vi.fn(),
  unstableCache: vi.fn((callback: (...args: unknown[]) => Promise<unknown>) => callback),
}))

vi.mock('next/cache', () => ({
  revalidatePath: cacheMocks.revalidatePath,
  revalidateTag: cacheMocks.revalidateTag,
  unstable_cache: cacheMocks.unstableCache,
}))

const now = new Date('2026-01-01T00:00:00.000Z')

const keyPair = () =>
  generateKeyPairSync('ed25519', {
    privateKeyEncoding: {
      type: 'pkcs8',
      format: 'pem',
    },
    publicKeyEncoding: {
      type: 'spki',
      format: 'pem',
    },
  })

const rsaKeyPair = () =>
  generateKeyPairSync('rsa', {
    modulusLength: 2048,
  })

type MockPayload = {
  create: ReturnType<typeof vi.fn>
  delete: ReturnType<typeof vi.fn>
  find: ReturnType<typeof vi.fn>
  update: ReturnType<typeof vi.fn>
}

let currentPublicKey = ''

beforeEach(() => {
  // OIDC discovery and JWKS are cached per process; each test brings its own issuer keys.
  resetGitHubOidcKeyCaches()
  cacheMocks.revalidatePath.mockClear()
  cacheMocks.revalidateTag.mockClear()
  cacheMocks.unstableCache.mockClear()
})

const getEqualsConstraint = (where: unknown, field: string): string | undefined => {
  if (typeof where !== 'object' || where === null || Array.isArray(where)) {
    return undefined
  }

  const fieldConstraint = (where as Record<string, unknown>)[field]

  if (
    typeof fieldConstraint !== 'object' ||
    fieldConstraint === null ||
    Array.isArray(fieldConstraint)
  ) {
    return undefined
  }

  const value = (fieldConstraint as Record<string, unknown>).equals

  return typeof value === 'string' ? value : undefined
}

const filterDocsByEquals = (docs: unknown[], where: unknown, field: string): unknown[] => {
  const expected = getEqualsConstraint(where, field)

  if (!expected) {
    return docs
  }

  return docs.filter((doc) => {
    if (typeof doc !== 'object' || doc === null || Array.isArray(doc)) {
      return false
    }

    return (doc as Record<string, unknown>)[field] === expected
  })
}

const filterDocsByWhereEquals = (docs: unknown[], where: unknown): unknown[] => {
  if (typeof where !== 'object' || where === null || Array.isArray(where)) {
    return docs
  }

  const constraints = Object.entries(where as Record<string, unknown>).flatMap(
    ([field, constraint]) => {
      if (typeof constraint !== 'object' || constraint === null || Array.isArray(constraint)) {
        return []
      }

      const expected = (constraint as Record<string, unknown>).equals

      return expected === undefined ? [] : [{ expected, field }]
    },
  )

  if (constraints.length === 0) {
    return docs
  }

  return docs.filter((doc) => {
    if (typeof doc !== 'object' || doc === null || Array.isArray(doc)) {
      return false
    }

    const record = doc as Record<string, unknown>

    return constraints.every(({ expected, field }) => record[field] === expected)
  })
}

const createMockPayload = ({
  assetsFindError,
  docsAccess,
  docsGroups = [],
  docsSets = [],
  existingAssets = [],
  existingDocs = [],
  pages = [],
  replayNonce = false,
}: {
  assetsFindError?: Error
  docsAccess?: unknown[]
  docsGroups?: unknown[]
  docsSets?: unknown[]
  existingAssets?: unknown[]
  existingDocs?: unknown[]
  pages?: unknown[]
  replayNonce?: boolean
} = {}): MockPayload => ({
  // Mirrors the nonces collection's unique (keyId, nonce) index: a replayed nonce
  // fails to insert, and the existing unexpired row is then found.
  create: vi.fn(({ collection }) =>
    replayNonce && collection === 'docs-sync-nonces'
      ? Promise.reject(new Error('duplicate key value violates unique constraint'))
      : Promise.resolve({
          id: `${collection}-id`,
        }),
  ),
  delete: vi.fn(({ id }) =>
    Promise.resolve({
      id,
    }),
  ),
  find: vi.fn((args) => {
    const { collection } = args

    if (collection === 'docs-sync-nonces') {
      return Promise.resolve({
        docs: replayNonce ? [{ id: 'nonce-id', expiresAt: '2999-01-01T00:00:00.000Z' }] : [],
      })
    }

    if (collection === 'docs') {
      return Promise.resolve({
        docs: existingDocs,
      })
    }

    if (collection === DEFAULT_DOCS_ASSETS_COLLECTION_SLUG) {
      if (assetsFindError) {
        return Promise.reject(assetsFindError)
      }

      return Promise.resolve({
        docs: existingAssets,
      })
    }

    if (collection === DEFAULT_DOCS_GROUPS_COLLECTION_SLUG) {
      return Promise.resolve({
        docs: docsGroups,
      })
    }

    if (collection === DEFAULT_DOCS_SETS_COLLECTION_SLUG) {
      const resolvedDocsSets =
        docsSets.length > 0
          ? docsSets
          : [
              {
                id: 'docs-set-id',
                slug: 'main-docs',
                branch: 'main',
                title: 'Main Docs',
              },
            ]

      return Promise.resolve({
        docs: filterDocsByEquals(resolvedDocsSets, args.where, 'slug'),
      })
    }

    if (collection === DEFAULT_DOCS_ACCESS_COLLECTION_SLUG) {
      const resolvedDocsAccess = docsAccess ?? [
        {
          id: 'access-key-id',
          accessType: 'ed25519',
          identityKey: 'ed25519:test-key',
          keyId: 'test-key',
          publicKey: currentPublicKey,
          title: 'Test Key',
        },
        {
          id: 'access-github-id',
          accessType: 'githubOidc',
          identityKey: 'githubOidc:valkyrianlabs',
          limitRepos: false,
          owner: 'valkyrianlabs',
          title: 'Valkyrian Labs',
        },
      ]

      return Promise.resolve({
        docs: filterDocsByWhereEquals(resolvedDocsAccess, args.where),
      })
    }

    if (collection === 'pages') {
      return Promise.resolve({
        docs: pages,
      })
    }

    return Promise.resolve({
      docs: [],
    })
  }),
  update: vi.fn(({ id, collection }) =>
    Promise.resolve({
      id,
      collection,
    }),
  ),
})

const createManifest = (overrides: Record<string, unknown> = {}) => ({
  ...buildDocsManifest({
    files: [
      {
        content: '# Home\n',
        path: 'index.md',
      },
    ],
    repository: 'valkyrianlabs/payload-markdown',
    sourceId: 'main-docs',
  }),
  ...overrides,
})

const signBody = ({
  body,
  keyId = 'test-key',
  nonce = 'nonce-1',
  path = '/api/documentation/sync',
  privateKey,
  timestamp = now.toISOString(),
}: {
  body: string
  keyId?: string
  nonce?: string
  path?: string
  privateKey: Buffer | string
  timestamp?: string
}): Headers => {
  const bodySha256 = sha256Hex(body)
  const canonicalString = buildCanonicalSigningString({
    bodySha256,
    method: 'POST',
    nonce,
    path,
    timestamp,
  })
  const signature = sign(null, Buffer.from(canonicalString), privateKey).toString('base64')

  return new Headers({
    'X-VL-MD-DOCS-Body-SHA256': bodySha256,
    'X-VL-MD-DOCS-Key-Id': keyId,
    'X-VL-MD-DOCS-Nonce': nonce,
    'X-VL-MD-DOCS-Signature': signature,
    'X-VL-MD-DOCS-Timestamp': timestamp,
  })
}

const createOidcTokenFixture = (payloadOverrides: Record<string, unknown> = {}) => {
  const { privateKey, publicKey } = rsaKeyPair()
  const kid = `kid-${randomUUID()}`
  const header = {
    alg: 'RS256',
    kid,
    typ: 'JWT',
  }
  const payload = {
    actor: 'octocat',
    aud: 'main-docs',
    event_name: 'push',
    exp: Math.floor(now.getTime() / 1000) + 600,
    iat: Math.floor(now.getTime() / 1000),
    iss: 'https://token.actions.githubusercontent.com',
    jti: `jti-${randomUUID()}`,
    ref: 'refs/heads/main',
    repository: 'valkyrianlabs/payload-markdown-docs',
    repository_owner: 'valkyrianlabs',
    sha: 'abc123',
    sub: 'repo:valkyrianlabs/payload-markdown-docs:ref:refs/heads/main',
    ...payloadOverrides,
  }
  const encodedHeader = toBase64Url(JSON.stringify(header))
  const encodedPayload = toBase64Url(JSON.stringify(payload))
  const signature = sign(
    'RSA-SHA256',
    Buffer.from(`${encodedHeader}.${encodedPayload}`),
    privateKey,
  )
  const jwk = {
    ...publicKey.export({
      format: 'jwk',
    }),
    kid,
  } as Record<string, unknown>
  const jwksUrl = `https://example.test/${kid}/jwks`

  return {
    fetchJson: vi.fn((url: string) =>
      Promise.resolve(
        url.endsWith('/.well-known/openid-configuration')
          ? {
              jwks_uri: jwksUrl,
            }
          : {
              keys: [jwk],
            },
      ),
    ),
    token: `${encodedHeader}.${encodedPayload}.${toBase64Url(signature)}`,
  }
}

const oidcHeaders = ({ body, token }: { body: string; token: string }): Headers =>
  new Headers({
    Authorization: `Bearer ${token}`,
    'X-VL-MD-DOCS-Body-SHA256': sha256Hex(body),
  })

const createRequest = ({
  body,
  headers,
  method = 'POST',
  payload = createMockPayload(),
  url = 'https://example.test/api/documentation/sync',
}: {
  body?: string
  headers?: Headers
  method?: string
  payload?: MockPayload
  url?: string
}): PayloadRequest =>
  Object.assign(
    new Request(url, {
      body,
      headers,
      method,
    }),
    {
      payload,
    },
  ) as unknown as PayloadRequest

const createEndpointForTests = ({
  allowHardDelete = false,
  allowPublish = false,
  allowWrites = false,
  deleteBehavior,
  diagnostics,
  docsEnableDrafts = false,
  docsSetsEnabled = true,
  publicKey,
  revalidate,
  routingPagesEnabled = false,
  syncRunsEnabled = true,
}: {
  allowHardDelete?: boolean
  allowPublish?: boolean
  allowWrites?: boolean
  deleteBehavior?: 'archive' | 'delete' | 'draft' | 'ignore'
  diagnostics?: Parameters<typeof createSyncEndpoint>[0]['diagnostics']
  docsEnableDrafts?: boolean
  docsSetsEnabled?: boolean
  publicKey: string
  revalidate?: false
  routingPagesEnabled?: boolean
  syncRunsEnabled?: boolean
}) => {
  currentPublicKey = publicKey

  return createSyncEndpoint({
    allowHardDelete,
    allowPublish,
    allowWrites,
    auth: {
      ed25519: true,
    },
    deleteBehavior,
    diagnostics,
    docsAccessCollectionSlug: DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
    docsAccessEnabled: true,
    docsAssetsCollectionSlug: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
    docsAssetsEnabled: true,
    docsCollectionSlug: 'docs',
    docsEnabled: true,
    docsEnableDrafts,
    docsGroupsCollectionSlug: DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
    docsSetsCollectionSlug: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
    docsSetsEnabled,
    endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
    getNow: () => now,
    markdownFieldName: 'content',
    noncesCollectionSlug: 'docs-sync-nonces',
    noncesEnabled: true,
    revalidate,
    routing: {
      pages: {
        allowBridgePages: true,
        bridgeField: 'docsBridge',
        collection: 'pages',
        enabled: routingPagesEnabled,
        routeField: 'slug',
      },
    },
    syncRunsCollectionSlug: 'docs-sync-runs',
    syncRunsEnabled,
  })
}

const callEndpoint = async ({
  body = JSON.stringify(createManifest()),
  endpointOptions = {},
  headers,
  payload,
  publicKey,
}: {
  body?: string
  endpointOptions?: {
    allowHardDelete?: boolean
    allowPublish?: boolean
    allowWrites?: boolean
    deleteBehavior?: 'archive' | 'delete' | 'draft' | 'ignore'
    diagnostics?: Parameters<typeof createSyncEndpoint>[0]['diagnostics']
    docsEnableDrafts?: boolean
    docsSetsEnabled?: boolean
    revalidate?: false
    routingPagesEnabled?: boolean
    syncRunsEnabled?: boolean
  }
  headers?: Headers
  payload?: MockPayload
  publicKey: string
}) => {
  const endpoint = createEndpointForTests({
    ...endpointOptions,
    publicKey,
  })
  const response = await endpoint.handler(
    createRequest({
      body,
      headers,
      payload,
    }),
  )

  return {
    json: (await response.json()) as Record<string, unknown>,
    response,
  }
}

const createOidcEndpointForTests = ({
  allowPublish = false,
  allowWrites = false,
  fetchJson,
}: {
  allowPublish?: boolean
  allowWrites?: boolean
  fetchJson: NonNullable<Parameters<typeof createSyncEndpoint>[0]['oidcFetchJson']>
}) =>
  createSyncEndpoint({
    allowPublish,
    allowWrites,
    auth: {
      githubOidc: true,
    },
    docsAccessCollectionSlug: DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
    docsAccessEnabled: true,
    docsCollectionSlug: 'docs',
    docsEnabled: true,
    docsEnableDrafts: true,
    docsGroupsCollectionSlug: DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
    docsSetsCollectionSlug: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
    docsSetsEnabled: true,
    endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
    getNow: () => now,
    markdownFieldName: 'content',
    noncesCollectionSlug: 'docs-sync-nonces',
    noncesEnabled: true,
    oidcFetchJson: fetchJson,
    syncRunsCollectionSlug: 'docs-sync-runs',
    syncRunsEnabled: true,
  })

const createMultiAuthEndpointForTests = ({
  fetchJson,
  publicKey,
}: {
  fetchJson: NonNullable<Parameters<typeof createSyncEndpoint>[0]['oidcFetchJson']>
  publicKey: string
}) => {
  currentPublicKey = publicKey

  return createSyncEndpoint({
    auth: {
      ed25519: true,
      githubOidc: true,
    },
    docsAccessCollectionSlug: DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
    docsAccessEnabled: true,
    docsCollectionSlug: 'docs',
    docsEnabled: true,
    docsEnableDrafts: true,
    docsGroupsCollectionSlug: DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
    docsSetsCollectionSlug: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
    docsSetsEnabled: true,
    endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
    getNow: () => now,
    markdownFieldName: 'content',
    noncesCollectionSlug: 'docs-sync-nonces',
    noncesEnabled: true,
    oidcFetchJson: fetchJson,
    syncRunsCollectionSlug: 'docs-sync-runs',
    syncRunsEnabled: true,
  })
}

const createCmsManagedEndpointForTests = ({
  allowPublish = false,
  allowWrites = false,
  auth,
  fetchJson,
  syncRunsEnabled = true,
}: {
  allowPublish?: boolean
  allowWrites?: boolean
  auth?: Parameters<typeof createSyncEndpoint>[0]['auth']
  fetchJson?: NonNullable<Parameters<typeof createSyncEndpoint>[0]['oidcFetchJson']>
  syncRunsEnabled?: boolean
} = {}) =>
  createSyncEndpoint({
    allowPublish,
    allowWrites,
    auth,
    docsAccessCollectionSlug: DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
    docsAccessEnabled: true,
    docsCollectionSlug: 'docs',
    docsEnabled: true,
    docsEnableDrafts: true,
    docsGroupsCollectionSlug: DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
    docsSetsCollectionSlug: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
    docsSetsEnabled: true,
    endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
    getNow: () => now,
    markdownFieldName: 'content',
    noncesCollectionSlug: 'docs-sync-nonces',
    noncesEnabled: true,
    oidcFetchJson: fetchJson,
    syncRunsCollectionSlug: 'docs-sync-runs',
    syncRunsEnabled,
  })

const callOidcEndpoint = async ({
  body = JSON.stringify(createManifest()),
  endpointOptions = {},
  headers,
  payload = createMockPayload(),
  tokenFixture = createOidcTokenFixture(),
}: {
  body?: string
  endpointOptions?: {
    allowPublish?: boolean
    allowWrites?: boolean
  }
  headers?: Headers
  payload?: MockPayload
  tokenFixture?: ReturnType<typeof createOidcTokenFixture>
}) => {
  const endpoint = createOidcEndpointForTests({
    ...endpointOptions,
    fetchJson: tokenFixture.fetchJson,
  })
  const response = await endpoint.handler(
    createRequest({
      body,
      headers:
        headers ??
        oidcHeaders({
          body,
          token: tokenFixture.token,
        }),
      payload,
    }),
  )

  return {
    json: (await response.json()) as Record<string, unknown>,
    payload,
    response,
  }
}

describe('sync endpoint registration', () => {
  it('does not register the endpoint when the plugin is disabled', () => {
    const incomingConfig = {
      collections: [],
    } as unknown as Config
    const transformedConfig = payloadMarkdownDocs({ enabled: false })(incomingConfig) as Config

    expect(transformedConfig.endpoints).toBeUndefined()
  })

  it('registers the sync endpoint when the plugin is enabled', () => {
    const config = payloadMarkdownDocs({ enabled: true })({
      collections: [],
    } as unknown as Config) as Config

    expect(config.endpoints).toContainEqual(
      expect.objectContaining({
        method: 'post',
        path: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
      }),
    )
  })
})

describe('sync endpoint dry-run handling', () => {
  it('rejects requests when auth is not configured', async () => {
    const endpoint = createSyncEndpoint({
      docsAccessCollectionSlug: DEFAULT_DOCS_ACCESS_COLLECTION_SLUG,
      docsAccessEnabled: true,
      docsCollectionSlug: 'docs',
      docsEnabled: true,
      docsEnableDrafts: false,
      docsGroupsCollectionSlug: DEFAULT_DOCS_GROUPS_COLLECTION_SLUG,
      docsSetsCollectionSlug: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
      docsSetsEnabled: true,
      endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
      getNow: () => now,
      markdownFieldName: 'content',
      noncesCollectionSlug: 'docs-sync-nonces',
      noncesEnabled: true,
      syncRunsCollectionSlug: 'docs-sync-runs',
      syncRunsEnabled: true,
    })
    const response = await endpoint.handler(
      createRequest({
        body: JSON.stringify(createManifest()),
      }),
    )
    const body = (await response.json()) as { error?: { code?: string } }

    expect(response.status).toBe(401)
    expect(body.error?.code).toBe('auth_disabled')
  })

  it('rejects missing signed headers', async () => {
    const { publicKey } = keyPair()
    const { json, response } = await callEndpoint({
      body: JSON.stringify(createManifest()),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(401)
    expect(json).toMatchObject({
      error: {
        code: 'missing_header',
      },
      ok: false,
    })
  })

  it('rejects unknown key ids', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        keyId: 'unknown',
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({
      code: 'unknown_key',
    })
  })

  it('rejects body hash mismatches', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const headers = signBody({
      body,
      privateKey,
    })
    headers.set('X-VL-MD-DOCS-Body-SHA256', '0'.repeat(64))

    const { json, response } = await callEndpoint({
      body,
      headers,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({
      code: 'body_hash_mismatch',
    })
  })

  it('rejects invalid signatures', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const headers = signBody({
      body,
      privateKey,
    })
    headers.set('X-VL-MD-DOCS-Signature', 'invalid')

    const { json, response } = await callEndpoint({
      body,
      headers,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({
      code: 'invalid_signature',
    })
  })

  it('rejects timestamps outside the allowed skew', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const headers = signBody({
      body,
      privateKey,
      timestamp: '2025-01-01T00:00:00.000Z',
    })

    const { json, response } = await callEndpoint({
      body,
      headers,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({
      code: 'invalid_timestamp',
    })
  })

  it('rejects nonce replays', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload: createMockPayload({
        replayNonce: true,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({
      code: 'nonce_replay',
    })
  })

  it('rejects invalid manifests', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ files: [] }))
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(400)
    expect(json.error).toMatchObject({
      code: 'invalid_manifest',
      // Validation issues are returned so the CLI can print them (CLI-6, DOCS-17).
      issues: [expect.objectContaining({ code: 'empty_manifest', severity: 'error' })],
    })
  })

  it('names the manifest files behind duplicate routes', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      buildDocsManifest({
        files: [
          { content: '# Sub\n', path: 'sub.md' },
          { content: '# Sub index\n', path: 'sub/index.md' },
        ],
        sourceId: 'main-docs',
      }),
    )
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({ body, privateKey }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({
      code: 'route_collision',
      issues: [
        expect.objectContaining({
          code: 'exact_route_collision',
          message: expect.stringContaining('sub.md, sub/index.md'),
          severity: 'error',
        }),
      ],
      message: 'Two or more manifest files resolve to the same route.',
    })
    expect(json.routeCollisions).toEqual([
      expect.objectContaining({ paths: ['sub.md', 'sub/index.md'], reason: 'exact_route_collision' }),
    ])
  })

  it('rejects unknown sources when no docs set or configured source matches', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      createManifest({
        source: {
          id: 'unknown-docs',
          root: 'docs',
        },
      }),
    )
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(400)
    expect(json.error).toMatchObject({ code: 'source_not_allowed' })
  })

  it('returns structured errors for unexpected endpoint failures', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload()
    payload.find.mockRejectedValueOnce(new Error('database unavailable'))

    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(500)
    expect(json.error).toMatchObject({
      code: 'sync_endpoint_failed',
    })
    // Raw database messages are logged server-side, never echoed to the client.
    expect(json.error.message).not.toContain('database unavailable')
  })

  it('does not require docs asset storage for docs-only manifests', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload({
      assetsFindError: new Error(
        'Failed query: relation "payload_markdown_docs_assets" does not exist',
      ),
    })

    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    // Existing assets are still looked up (so `assets: []` can archive them, DOCS-9),
    // but a missing assets table does not fail a docs-only manifest.
    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      ok: true,
    })
  })

  it('archives every existing asset when the manifest drops all assets', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ assets: [], mode: 'sync', publish: true }))
    const payload = createMockPayload({
      existingAssets: [
        {
          id: 'asset-1',
          content: '# Skill\n',
          contentType: 'text/markdown; charset=utf-8',
          kind: 'skill',
          route: '/main-docs/skills/codex/SKILL.md',
          sourcePath: 'skills/main-docs/codex/SKILL.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Skill\n'),
            managedBy: MANAGED_BY,
            sourceId: 'main-docs',
          },
        },
        {
          id: 'asset-2',
          content: '# Old\n',
          contentType: 'text/markdown; charset=utf-8',
          kind: 'skill',
          route: '/main-docs/skills/codex/old.md',
          sourcePath: 'skills/main-docs/codex/old.md',
          sync: {
            archived: true,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: MANAGED_BY,
            sourceId: 'main-docs',
          },
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowPublish: true,
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    // Only the live asset is archived; the already-archived one is left alone (DOCS-10).
    expect(json.summary).toMatchObject({ assetArchive: 1 })
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'asset-1',
        collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
        data: expect.objectContaining({
          sync: expect.objectContaining({ archived: true }),
        }),
      }),
    )
    expect(payload.update).not.toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'asset-2',
      }),
    )
  })

  it('returns a migration hint when docs asset storage is missing for asset manifests', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      buildDocsManifest({
        assets: [
          {
            content: '# Main Docs\n',
            contentType: 'text/plain; charset=utf-8',
            kind: 'llms',
            path: 'llms.txt',
            route: '/llms.txt',
          },
        ],
        files: [
          {
            content: '# Home\n',
            path: 'index.md',
          },
        ],
        repository: 'valkyrianlabs/payload-markdown',
        sourceId: 'main-docs',
      }),
    )
    const payload = createMockPayload({
      // Shape of a real drizzle error for a missing table: the driver error is the cause.
      assetsFindError: new Error('Failed query: select count(*) from "payload_markdown_docs_assets"', {
        cause: new Error('relation "payload_markdown_docs_assets" does not exist'),
      }),
    })

    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(500)
    expect(json.error).toMatchObject({
      code: 'assets_storage_unavailable',
    })
    expect(JSON.stringify(json.error)).toContain('Run Payload locally')
    expect(JSON.stringify(json.error)).toContain(DEFAULT_DOCS_ASSETS_COLLECTION_SLUG)
  })

  it('rejects sync mode when writes are not enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(403)
    expect(json.error).toMatchObject({
      code: 'sync_writes_disabled',
    })
  })

  it('accepts valid signed dry-run requests and writes only audit/nonce records', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      dryRun: true,
      ok: true,
      summary: {
        create: 1,
        update: 0,
      },
      syncRunId: 'docs-sync-runs-id',
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
      }),
    )
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-nonces',
      }),
    )
    expect(payload.create).not.toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
      }),
    )
  })

  it('rejects OIDC requests without Authorization in github-oidc mode', async () => {
    const body = JSON.stringify(createManifest())
    const { json, response } = await callOidcEndpoint({
      body,
      headers: new Headers({
        'X-VL-MD-DOCS-Body-SHA256': sha256Hex(body),
      }),
    })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({
      code: 'missing_header',
    })
  })

  it('accepts valid GitHub OIDC dry-run requests without Ed25519 headers', async () => {
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload()
    const { json, response } = await callOidcEndpoint({
      body,
      payload,
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      dryRun: true,
      ok: true,
      summary: {
        create: 1,
      },
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-nonces',
        data: expect.objectContaining({
          keyId: 'github-oidc:valkyrianlabs/payload-markdown-docs',
        }),
      }),
    )
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          actor: 'octocat',
          branch: 'refs/heads/main',
          commit: 'abc123',
          keyId: 'github-oidc:valkyrianlabs/payload-markdown-docs',
          repository: 'valkyrianlabs/payload-markdown-docs',
        }),
      }),
    )
  })

  it('accepts Ed25519 and GitHub OIDC requests on one endpoint', async () => {
    const { privateKey, publicKey } = keyPair()
    const tokenFixture = createOidcTokenFixture()
    const endpoint = createMultiAuthEndpointForTests({
      fetchJson: tokenFixture.fetchJson,
      publicKey: publicKey.toString(),
    })
    const body = JSON.stringify(createManifest())

    const signedResponse = await endpoint.handler(
      createRequest({
        body,
        headers: signBody({
          body,
          nonce: 'ed25519-nonce',
          privateKey,
        }),
      }),
    )
    const signedBody = (await signedResponse.json()) as Record<string, unknown>

    expect(signedResponse.status).toBe(200)
    expect(signedBody).toMatchObject({
      ok: true,
      syncRunId: 'docs-sync-runs-id',
    })

    const oidcResponse = await endpoint.handler(
      createRequest({
        body,
        headers: oidcHeaders({
          body,
          token: tokenFixture.token,
        }),
      }),
    )
    const oidcBody = (await oidcResponse.json()) as Record<string, unknown>

    expect(oidcResponse.status).toBe(200)
    expect(oidcBody).toMatchObject({
      ok: true,
      syncRunId: 'docs-sync-runs-id',
    })
  })

  it('accepts signed requests using Access Ed25519 keys and docs set slugs', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      ok: true,
      summary: {
        create: 1,
      },
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          docsSet: 'docs-set-1',
          route: '/main-docs',
        }),
      }),
    )
  })

  it('accepts GitHub OIDC using Access records with repo limiting', async () => {
    const tokenFixture = createOidcTokenFixture()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload({
      docsAccess: [
        {
          id: 'access-github-id',
          accessType: 'githubOidc',
          identityKey: 'githubOidc:valkyrianlabs',
          limitRepos: true,
          owner: 'valkyrianlabs',
          repositories: [
            {
              value: 'payload-markdown-docs',
            },
          ],
          title: 'Valkyrian Labs',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
        },
      ],
    })
    const { json, response } = await callOidcEndpoint({
      body,
      payload,
      tokenFixture,
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      ok: true,
      summary: {
        create: 1,
      },
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          repository: 'valkyrianlabs/payload-markdown-docs',
          sourceId: 'main-docs',
        }),
      }),
    )
  })

  it('accepts GitHub OIDC tag refs when advanced workflow security is disabled', async () => {
    const tokenFixture = createOidcTokenFixture({
      ref: 'refs/tags/v0.6.0',
      sub: 'repo:valkyrianlabs/payload-markdown-docs:ref:refs/tags/v0.6.0',
      workflow_ref:
        'valkyrianlabs/payload-markdown-docs/.github/workflows/release.yml@refs/tags/v0.6.0',
    })
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          advancedSecurity: {
            allowedWorkflowRefs: [
              {
                value:
                  'valkyrianlabs/payload-markdown-docs/.github/workflows/publish-docs.yml@refs/heads/main',
              },
            ],
            enabled: false,
          },
          branch: 'main',
        },
      ],
    })
    const { json, response } = await callOidcEndpoint({
      body,
      payload,
      tokenFixture,
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      ok: true,
      summary: {
        create: 1,
      },
    })
  })

  it('rejects tag refs when the docs set disables them', async () => {
    const tokenFixture = createOidcTokenFixture({
      ref: 'refs/tags/anything',
      repository: 'valkyrianlabs/unrelated-repo',
      sub: 'repo:valkyrianlabs/unrelated-repo:ref:refs/tags/anything',
    })
    const payload = createMockPayload({
      docsSets: [{ id: 'docs-set-1', slug: 'main-docs', allowTagRefs: false, branch: 'main' }],
    })
    const { json, response } = await callOidcEndpoint({ payload, tokenFixture })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({ code: 'oidc_ref_not_allowed' })
  })

  it('binds GitHub OIDC publishing to the docs set repositories when listed', async () => {
    const tokenFixture = createOidcTokenFixture({
      repository: 'valkyrianlabs/unrelated-repo',
      sub: 'repo:valkyrianlabs/unrelated-repo:ref:refs/heads/main',
    })
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          repositories: [{ value: 'payload-markdown-docs' }],
        },
      ],
    })
    const { json, response } = await callOidcEndpoint({ payload, tokenFixture })

    expect(response.status).toBe(401)
    expect(json.error).toMatchObject({ code: 'oidc_repository_not_allowed' })

    const allowed = await callOidcEndpoint({
      payload: createMockPayload({
        docsSets: [
          {
            id: 'docs-set-1',
            slug: 'main-docs',
            branch: 'main',
            repositories: [{ value: 'valkyrianlabs/payload-markdown-docs' }],
          },
        ],
      }),
    })

    expect(allowed.response.status).toBe(200)
  })

  it('rejects OIDC Access records scoped to other docs sets', async () => {
    const { json, response } = await callOidcEndpoint({
      payload: createMockPayload({
        docsAccess: [
          {
            id: 'access-github-id',
            accessType: 'githubOidc',
            docsSets: ['some-other-set'],
            identityKey: 'githubOidc:valkyrianlabs',
            limitRepos: false,
            owner: 'valkyrianlabs',
          },
        ],
      }),
    })

    expect(response.status).toBe(403)
    expect(json.error).toMatchObject({ code: 'oidc_repository_not_allowed' })
  })

  it('limits Ed25519 keys to their allowed docs sets', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const accessFor = (docsSets: unknown[]) => [
      {
        id: 'access-key-id',
        accessType: 'ed25519',
        docsSets,
        identityKey: 'ed25519:test-key',
        keyId: 'test-key',
        publicKey: publicKey.toString(),
      },
    ]

    const denied = await callEndpoint({
      body,
      headers: signBody({ body, nonce: 'scope-1', privateKey }),
      payload: createMockPayload({ docsAccess: accessFor([{ id: 'other-set' }]) }),
      publicKey: publicKey.toString(),
    })

    expect(denied.response.status).toBe(403)
    expect(denied.json.error).toMatchObject({ code: 'source_not_allowed' })

    const allowed = await callEndpoint({
      body,
      headers: signBody({ body, nonce: 'scope-2', privateKey }),
      payload: createMockPayload({ docsAccess: accessFor(['docs-set-id']) }),
      publicKey: publicKey.toString(),
    })

    expect(allowed.response.status).toBe(200)
  })

  it('rejects asset content types that could execute on the site origin', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      createManifest({
        assets: [
          {
            content: '<script>alert(1)</script>',
            contentType: 'text/html',
            kind: 'skill',
            path: 'skills/main-docs/codex/x.html',
          },
        ],
      }),
    )
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({ body, privateKey }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(400)
    expect(json.error).toMatchObject({
      code: 'invalid_manifest',
      issues: [
        expect.objectContaining({
          code: 'invalid_asset',
          path: 'skills/main-docs/codex/x.html',
          severity: 'error',
        }),
      ],
    })
  })

  it('defers asset writes in non-publish syncs when drafts are enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      createManifest({
        assets: [
          {
            content: '# Skill\n',
            contentType: 'text/markdown; charset=utf-8',
            kind: 'skill',
            path: 'skills/main-docs/codex/SKILL.md',
          },
        ],
        mode: 'sync',
        publish: false,
      }),
    )
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: { allowPublish: true, allowWrites: true, docsEnableDrafts: true },
      headers: signBody({ body, privateKey }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ assetCreate: 0 })
    expect(json.warnings).toContainEqual(
      expect.objectContaining({ code: 'assets_deferred_until_publish' }),
    )
    expect(payload.create).not.toHaveBeenCalledWith(
      expect.objectContaining({ collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG }),
    )
  })

  it('does not reveal whether a docs set exists before authentication', async () => {
    const endpoint = createCmsManagedEndpointForTests({
      auth: {
        ed25519: true,
      },
    })

    for (const id of ['unknown-docs', 'main-docs']) {
      const payload = createMockPayload()
      const body = JSON.stringify(createManifest({ source: { id } }))
      const response = await endpoint.handler(createRequest({ body, payload }))
      const json = (await response.json()) as { error: { code: string } }

      expect(response.status).toBe(401)
      expect(json.error.code).toBe('missing_header')
      // No docs-set lookup happens for unauthenticated requests (DOCS-15).
      expect(payload.find).not.toHaveBeenCalledWith(
        expect.objectContaining({ collection: DEFAULT_DOCS_SETS_COLLECTION_SLUG }),
      )
    }
  })

  it('rejects non-slug source ids before any database access', async () => {
    const endpoint = createCmsManagedEndpointForTests({
      auth: {
        ed25519: true,
      },
    })

    for (const id of [{ like: '%' }, ['a', 'b'], 12345, 'x'.repeat(300), '../etc']) {
      const payload = createMockPayload()
      const body = JSON.stringify(createManifest({ source: { id } }))
      const response = await endpoint.handler(createRequest({ body, payload }))
      const json = (await response.json()) as { error: { code: string; message: string } }

      expect(response.status).toBe(400)
      expect(json.error.code).toBe('source_not_allowed')
      expect(json.error.message.length).toBeLessThan(200)
      expect(payload.find).not.toHaveBeenCalled()
    }
  })

  it('rejects oversized bodies from Content-Length without reading them', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const headers = signBody({ body, privateKey })
    headers.set('content-length', String(10_000_000))
    const payload = createMockPayload()
    const endpoint = createEndpointForTests({ publicKey: publicKey.toString() })
    const response = await endpoint.handler(createRequest({ body, headers, payload }))

    expect(response.status).toBe(413)
    expect(((await response.json()) as { error: unknown }).error).toMatchObject({
      issues: [
        expect.objectContaining({
          code: 'body_too_large',
          message: 'Body is 10000000 bytes; limit is 5000000 bytes.',
        }),
      ],
    })
    expect(payload.find).not.toHaveBeenCalled()
  })

  it('stores Ed25519 nonces until the signed timestamp leaves the skew window', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload()
    const { response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
        timestamp: new Date(now.getTime() + 299_000).toISOString(),
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    const nonceCreate = payload.create.mock.calls.find(
      ([args]) => (args as { collection: string }).collection === 'docs-sync-nonces',
    )?.[0] as { data: { expiresAt: string } }

    // signed at now+299s, accepted until now+599s: the row must outlive that.
    expect(Date.parse(nonceCreate.data.expiresAt)).toBeGreaterThan(now.getTime() + 599_000)
  })

  it('stores GitHub OIDC jti values until exp plus the allowed skew', async () => {
    const tokenFixture = createOidcTokenFixture()
    const { payload, response } = await callOidcEndpoint({ tokenFixture })

    expect(response.status).toBe(200)
    const nonceCreate = payload.create.mock.calls.find(
      ([args]) => (args as { collection: string }).collection === 'docs-sync-nonces',
    )?.[0] as { data: { expiresAt: string } }
    const exp = Math.floor(now.getTime() / 1000) + 600

    // Tokens stay acceptable until exp + 300s skew (DOCS-7).
    expect(Date.parse(nonceCreate.data.expiresAt)).toBeGreaterThanOrEqual((exp + 300) * 1000)
  })

  it('rejects repeated GitHub OIDC jti values as replay', async () => {
    const { json, response } = await callOidcEndpoint({
      payload: createMockPayload({
        replayNonce: true,
      }),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({
      code: 'oidc_replay',
    })
  })

  it('applies sync mode with valid GitHub OIDC when writes are enabled', async () => {
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload()
    const { json, response } = await callOidcEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      payload,
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      dryRun: false,
      ok: true,
      summary: {
        create: 1,
      },
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
      }),
    )
  })

  it('reads existing docs and includes them in the dry-run plan', async () => {
    const { privateKey, publicKey } = keyPair()
    const manifest = createManifest()
    const body = JSON.stringify(manifest)
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Home\n',
          route: '/main-docs',
          sourceHash: sha256Hex('# Home\n'),
          sourcePath: 'index.md',
          sync: {
            archived: false,
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Home\n'),
            sourceId: 'main-docs',
          },
          title: 'Home',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({
      create: 0,
      unchanged: 1,
    })
    expect(payload.find).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
      }),
    )
  })

  it('rejects sync mode when audit collection is disabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        syncRunsEnabled: false,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(500)
    expect(json.error).toMatchObject({ code: 'audit_unavailable' })
  })

  it('rejects publish requests when publishing is disabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync', publish: true }))
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(403)
    expect(json.error).toMatchObject({ code: 'publish_disabled' })
  })

  it('accepts publish requests when publishing and drafts are enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync', publish: true }))
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowPublish: true,
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      publishRequested: true,
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          _status: 'published',
        }),
        draft: false,
      }),
    )
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
        data: expect.objectContaining({
          _status: 'published',
        }),
        draft: false,
      }),
    )
  })

  it('publishes unchanged draft docs when publish is requested', async () => {
    const { privateKey, publicKey } = keyPair()
    const manifest = createManifest({ mode: 'sync', publish: true })
    const body = JSON.stringify(manifest)
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          _status: 'draft',
          content: '# Home\n',
          route: '/main-docs',
          sourceHash: manifest.files[0]?.sha256,
          sourcePath: 'index.md',
          sync: {
            contentHashAtLastSync: sha256Hex('# Home\n'),
            managedBy: MANAGED_BY,
            sourceHashAtLastSync: manifest.files[0]?.sha256,
            sourceId: 'main-docs',
            sourcePath: 'index.md',
          },
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowPublish: true,
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ update: 1 })
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
        data: expect.objectContaining({
          _status: 'published',
        }),
        draft: false,
      }),
    )
  })

  it('creates draft docs when publish is not requested and drafts are enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.publishRequested).toBe(false)
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        data: expect.objectContaining({
          _status: 'draft',
        }),
        draft: true,
      }),
    )
    // A non-publish sync only records bookkeeping on the docs set's main record; it
    // never writes a docs-set version or changes its publish state (DOCS-11).
    expect(payload.update).not.toHaveBeenCalledWith(
      expect.objectContaining({
        collection: DEFAULT_DOCS_SETS_COLLECTION_SLUG,
      }),
    )
  })

  it('rejects publish requests when drafts are not enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync', publish: true }))
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowPublish: true,
        allowWrites: true,
        docsEnableDrafts: false,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(400)
    expect(json.error).toMatchObject({ code: 'publish_not_available' })
  })

  it('rejects draft delete behavior when drafts are unavailable', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        deleteBehavior: 'draft',
      },
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(400)
    expect(json.error).toMatchObject({ code: 'draft_behavior_not_available' })
  })

  it('rejects hard delete unless explicitly enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        deleteBehavior: 'delete',
      },
      headers: signBody({
        body,
        privateKey,
      }),
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(403)
    expect(json.error).toMatchObject({ code: 'hard_delete_disabled' })
  })

  it('applies valid sync mode by creating docs and updating audit', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({
      dryRun: false,
      ok: true,
      summary: {
        create: 1,
      },
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          content: '# Home\n',
        }),
      }),
    )
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          deleteBehavior: 'archive',
          publishRequested: false,
        }),
      }),
    )
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          status: 'success',
        }),
      }),
    )
    expect(JSON.stringify(json)).not.toContain('# Home')
  })

  it('revalidates auto-generated group index pages when syncing a docs set', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsGroups: [
        {
          id: 'docs-group-1',
          slug: 'plugins',
          pageMode: 'auto',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          group: 'docs-group-1',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json).toMatchObject({ ok: true })
    expect(cacheMocks.revalidatePath).toHaveBeenCalledWith('/plugins')
    expect(cacheMocks.revalidatePath).toHaveBeenCalledWith('/plugins/main-docs')
    // The sync updates the docs set (and may publish it): the nav tag expires
    // immediately, and no tag is revalidated stale-while-revalidate ('max').
    expect(cacheMocks.revalidateTag).toHaveBeenCalledWith('payload-markdown-docs:nav', { expire: 0 })
    expect(cacheMocks.revalidateTag).toHaveBeenCalledWith('sitemap:docs', { expire: 0 })
    expect(cacheMocks.revalidateTag.mock.calls.every((call: unknown[]) => call[1] !== 'max')).toBe(
      true,
    )
  })

  it('expires the nav tag even when sync revalidation is disabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsSets: [{ id: 'docs-set-1', slug: 'main-docs', branch: 'main' }],
    })
    const { response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
        revalidate: false,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(cacheMocks.revalidateTag.mock.calls).toEqual([['payload-markdown-docs:nav', { expire: 0 }]])
    expect(cacheMocks.revalidatePath).not.toHaveBeenCalled()
  })

  it('applies sync mode by creating llms and skill asset records', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      buildDocsManifest({
        assets: [
          {
            content: '# Main Docs\n',
            contentType: 'text/plain; charset=utf-8',
            kind: 'llms',
            path: 'llms.txt',
            route: '/llms.txt',
          },
          {
            content: '# Codex Skill\n',
            contentType: 'text/markdown; charset=utf-8',
            kind: 'skill',
            path: 'skills/main-docs/codex/SKILL.md',
          },
        ],
        files: [
          {
            content: '# Home\n',
            path: 'index.md',
          },
        ],
        mode: 'sync',
        sourceId: 'main-docs',
      }),
    )
    const payload = createMockPayload()
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({
      assetCreate: 2,
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
        data: expect.objectContaining({
          kind: 'llms',
          route: '/llms.txt',
          sourcePath: 'llms.txt',
        }),
      }),
    )
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
        data: expect.objectContaining({
          kind: 'skill',
          route: '/main-docs/skills/codex/SKILL.md',
          sourcePath: 'skills/main-docs/codex/SKILL.md',
        }),
      }),
    )
  })

  it('resolves docs sets by slug and derives the docs set route base', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ create: 1 })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          docsSet: 'docs-set-1',
          route: '/main-docs',
        }),
      }),
    )
    expect(payload.find).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        where: {
          or: [
            {
              docsSet: {
                equals: 'docs-set-1',
              },
            },
            {
              'sync.sourceId': {
                equals: 'main-docs',
              },
            },
          ],
        },
      }),
    )
  })

  it('derives product-nested docs routes below the docs segment', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsGroups: [
        {
          id: 'docs-group-1',
          slug: 'plugins',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          group: 'docs-group-1',
          routeMode: 'product-nested',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ create: 1 })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          docsSet: 'docs-set-1',
          route: '/plugins/main-docs/docs',
        }),
      }),
    )
  })

  it('keeps product-nested skill assets beside docs instead of under the docs segment', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(
      buildDocsManifest({
        assets: [
          {
            content: '# Codex Skill\n',
            contentType: 'text/markdown; charset=utf-8',
            kind: 'skill',
            path: 'skills/main-docs/codex/SKILL.md',
          },
        ],
        files: [
          {
            content: '# Home\n',
            path: 'index.md',
          },
        ],
        mode: 'sync',
        sourceId: 'main-docs',
      }),
    )
    const payload = createMockPayload({
      docsGroups: [
        {
          id: 'docs-group-1',
          slug: 'plugins',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          group: 'docs-group-1',
          routeMode: 'product-nested',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({
      assetCreate: 1,
      create: 1,
    })
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
        data: expect.objectContaining({
          route: '/plugins/main-docs/docs',
        }),
      }),
    )
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG,
        data: expect.objectContaining({
          kind: 'skill',
          route: '/plugins/main-docs/skills/codex/SKILL.md',
        }),
      }),
    )
  })

  it('rejects duplicate routes outside the resolved docs set', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
        },
      ],
      existingDocs: [
        {
          id: 'doc-from-other-set',
          docsSet: 'other-docs-set',
          route: '/main-docs',
          sourcePath: 'index.md',
          sync: {
            sourceId: 'other-docs',
          },
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({ code: 'route_collision' })
    expect(JSON.stringify(json)).toContain('existing_doc_route_collision')
    expect(payload.create).not.toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs',
      }),
    )
  })

  it('rejects Pages routes inside a docs set namespace when Pages checks are enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload({
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
        },
      ],
      pages: [
        {
          id: 'page-1',
          slug: '/main-docs/configuration',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        docsSetsEnabled: true,
        routingPagesEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({ code: 'route_collision' })
    expect(JSON.stringify(json)).toContain('descendant_route_collision')
  })

  it('allows Pages at product routes for product-nested docs sets', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      docsGroups: [
        {
          id: 'docs-group-1',
          slug: 'plugins',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          group: 'docs-group-1',
          routeMode: 'product-nested',
        },
      ],
      pages: [
        {
          id: 'page-1',
          slug: '/plugins/main-docs',
        },
      ],
    })
    const { response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsSetsEnabled: true,
        routingPagesEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
  })

  it('rejects Pages inside product-nested docs namespaces', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest())
    const payload = createMockPayload({
      docsGroups: [
        {
          id: 'docs-group-1',
          slug: 'plugins',
        },
      ],
      docsSets: [
        {
          id: 'docs-set-1',
          slug: 'main-docs',
          branch: 'main',
          group: 'docs-group-1',
          routeMode: 'product-nested',
        },
      ],
      pages: [
        {
          id: 'page-1',
          slug: '/plugins/main-docs/docs',
        },
      ],
    })
    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        docsSetsEnabled: true,
        routingPagesEnabled: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({ code: 'route_collision' })
    expect(JSON.stringify(json)).toContain('exact_route_collision')
  })

  it('updates changed docs in sync mode', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Old\n',
          route: '/docs',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'index.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Home',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ update: 1 })
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
      }),
    )
  })

  it('rejects records missing content hash tracking without docs writes', async () => {
    const { privateKey, publicKey } = keyPair()
    const previousManifest = buildDocsManifest({
      files: [
        {
          content: '---\ntitle: Home\n---\n# Old\n',
          path: 'index.md',
        },
      ],
      sourceId: 'main-docs',
    })
    const manifest = buildDocsManifest({
      files: [
        {
          content: '---\ntitle: Home\n---\n# New\n',
          path: 'index.md',
        },
      ],
      mode: 'sync',
      repository: 'valkyrianlabs/payload-markdown',
      sourceId: 'main-docs',
    })
    const body = JSON.stringify(manifest)
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Old\n',
          route: '/docs',
          sourceHash: previousManifest.files[0]?.sha256,
          sourcePath: 'index.md',
          sync: {
            archived: false,
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: previousManifest.files[0]?.sha256,
            sourceId: 'main-docs',
          },
          title: 'Home',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({ code: 'manual_edit_conflict' })
    expect(payload.update).not.toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
  })

  it('archives missing docs in sync mode', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify({
      ...createManifest({ mode: 'sync' }),
      files: [
        {
          content: '# New\n',
          path: 'new.md',
          sha256: sha256Hex('# New\n'),
        },
      ],
    })
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Old\n',
          route: '/docs/old',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'old.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Old',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ archive: 1, create: 1 })
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
        data: expect.objectContaining({
          sync: expect.objectContaining({
            archived: true,
          }),
        }),
      }),
    )
  })

  it('ignores missing docs in sync mode when server delete behavior is ignore', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify({
      ...createManifest({ mode: 'sync' }),
      files: [
        {
          content: '# New\n',
          path: 'new.md',
          sha256: sha256Hex('# New\n'),
        },
      ],
    })
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Old\n',
          route: '/docs/old',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'old.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Old',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        deleteBehavior: 'ignore',
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ archive: 0, create: 1 })
    expect(payload.update).not.toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
      }),
    )
  })

  it('drafts and archives missing docs in sync mode when delete behavior is draft', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify({
      ...createManifest({ mode: 'sync' }),
      files: [
        {
          content: '# New\n',
          path: 'new.md',
          sha256: sha256Hex('# New\n'),
        },
      ],
    })
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          _status: 'published',
          content: '# Old\n',
          route: '/docs/old',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'old.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Old',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        deleteBehavior: 'draft',
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ create: 1, draft: 1 })
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
        data: expect.objectContaining({
          _status: 'draft',
          sync: expect.objectContaining({
            archived: true,
          }),
        }),
      }),
    )
  })

  it('hard deletes missing docs only when explicitly enabled', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify({
      ...createManifest({ mode: 'sync' }),
      files: [
        {
          content: '# New\n',
          path: 'new.md',
          sha256: sha256Hex('# New\n'),
        },
      ],
    })
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Old\n',
          route: '/docs/old',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'old.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Old',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowHardDelete: true,
        allowWrites: true,
        deleteBehavior: 'delete',
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(json.summary).toMatchObject({ create: 1, delete: 1 })
    expect(payload.delete).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        collection: 'docs',
        overrideAccess: true,
      }),
    )
  })

  it('sets existing docs to draft when publish is not requested', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          _status: 'published',
          content: '# Old\n',
          route: '/docs',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'index.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Home',
        },
      ],
    })

    const { response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
        docsEnableDrafts: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(200)
    expect(payload.update).toHaveBeenCalledWith(
      expect.objectContaining({
        id: 'doc-1',
        data: expect.objectContaining({
          _status: 'draft',
        }),
      }),
    )
  })

  it('rejects sync mode on manual conflicts without docs writes', async () => {
    const { privateKey, publicKey } = keyPair()
    const body = JSON.stringify(createManifest({ mode: 'sync' }))
    const payload = createMockPayload({
      existingDocs: [
        {
          id: 'doc-1',
          content: '# Manual edit\n',
          route: '/docs',
          sourceHash: sha256Hex('# Old\n'),
          sourcePath: 'index.md',
          sync: {
            archived: false,
            contentHashAtLastSync: sha256Hex('# Old\n'),
            managedBy: 'payload-markdown-docs',
            sourceHashAtLastSync: sha256Hex('# Old\n'),
            sourceId: 'main-docs',
          },
          title: 'Home',
        },
      ],
    })

    const { json, response } = await callEndpoint({
      body,
      endpointOptions: {
        allowWrites: true,
      },
      headers: signBody({
        body,
        privateKey,
      }),
      payload,
      publicKey: publicKey.toString(),
    })

    expect(response.status).toBe(409)
    expect(json.error).toMatchObject({
      code: 'manual_edit_conflict',
      issues: [expect.objectContaining({ path: expect.any(String), severity: 'error' })],
    })
    expect(payload.create).not.toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
    expect(payload.update).not.toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
  })

  it('uses the actual request path in canonical signing', () => {
    expect(
      getCanonicalPathFromRequestUrl({
        endpointPath: DEFAULT_DOCS_SYNC_ENDPOINT_PATH,
        url: 'https://example.test/api/documentation/sync',
      }),
    ).toBe('/api/documentation/sync')
  })
})

describe('sync diagnostics (payload-markdown renderer, links and anchors)', () => {
  const existingDoc = (sourcePath: string, route: string, content: string) => ({
    id: `doc-${sourcePath}`,
    content,
    route,
    sourceHash: sha256Hex(content),
    sourcePath,
    sync: {
      archived: false,
      contentHashAtLastSync: sha256Hex(content),
      managedBy: MANAGED_BY,
      sourceHashAtLastSync: sha256Hex(content),
      sourceId: 'main-docs',
    },
    title: sourcePath,
  })
  const files = [
    {
      // Line 5 of the file (after three frontmatter lines and the blank line the parser drops).
      content: '---\ntitle: Home\n---\n\n# Home\n\n:::callout{theme="warning"}\nCareful.\n:::\n\nSee [install](./guide/install.md#setup), [gone](./guide/missing.md) and [here](#nowhere).\n',
      path: 'index.md',
    },
    {
      content: '# Install\n\n## Setup\n\nBack [home](../index.md#home) and [api](/main-docs/reference/api).\n',
      path: 'guide/install.md',
    },
    {
      content: '---\nslug: api\n---\n# API reference\n',
      path: 'reference/api-reference.md',
    },
  ]
  const manifest = (overrides: Record<string, unknown> = {}) =>
    createManifest({ ...buildDocsManifest({ files, sourceId: 'main-docs' }), ...overrides })
  const call = async ({
    body,
    endpointOptions,
    payload = createMockPayload(),
  }: {
    body: string
    endpointOptions?: Parameters<typeof callEndpoint>[0]['endpointOptions']
    payload?: MockPayload
  }) => {
    const { privateKey, publicKey } = keyPair()

    return {
      ...(await callEndpoint({
        body,
        endpointOptions,
        headers: signBody({ body, privateKey }),
        payload,
        publicKey: publicKey.toString(),
      })),
      payload,
    }
  }
  const items = (json: Record<string, unknown>) =>
    (json.diagnostics as { items: Array<Record<string, string>> }).items

  it('reports renderer diagnostics with file lines and broken links and anchors, without blocking', async () => {
    const { json, payload, response } = await call({ body: JSON.stringify(manifest()) })

    expect(response.status).toBe(200)
    expect(json.diagnostics).toMatchObject({
      counts: { error: 0, warning: 3 },
      omitted: 0,
      pages: { checked: 3, total: 3 },
      passed: true,
      scope: 'changed',
      status: 'checked',
      strict: false,
      version: 1,
    })
    expect(items(json)).toEqual([
      {
        code: 'unknown-theme',
        column: 1,
        line: 7,
        // The wording is payload-markdown's (it changes between versions); only its subject is pinned.
        message: expect.stringMatching(/"warning"/),
        path: 'index.md',
        severity: 'warning',
        source: 'theme',
      },
      {
        code: 'broken_link',
        column: 49,
        line: 11,
        message:
          'Link "./guide/missing.md" goes to /main-docs/guide/missing, which no page or file of this docs set serves after this sync.',
        path: 'index.md',
        severity: 'warning',
        source: 'link',
      },
      {
        code: 'broken_anchor',
        column: 80,
        line: 11,
        message: 'Link "#nowhere" goes to #nowhere, but this page has no element with that id.',
        path: 'index.md',
        severity: 'warning',
        source: 'link',
      },
    ])
    // Stored on the dry run's audit record; the summary counts are unchanged.
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          diagnostics: json.diagnostics,
          summary: expect.objectContaining({ warnings: 0 }),
          warnings: [],
        }),
      }),
    )
  })

  it('checks only created and changed pages, unless links can break elsewhere', async () => {
    const index = files[0]
    const install = files[1]
    const api = files[2]
    const existingDocs = [
      existingDoc('index.md', '/main-docs', index.content),
      existingDoc('guide/install.md', '/main-docs/guide/install', '# Install\n\n## Setup\n\nOld text.\n'),
      existingDoc('reference/api-reference.md', '/main-docs/reference/api', api.content),
    ]
    const changed = await call({
      body: JSON.stringify(manifest()),
      payload: createMockPayload({ existingDocs }),
    })

    expect(changed.json.diagnostics).toMatchObject({ pages: { checked: 1, total: 3 }, scope: 'changed' })
    expect(items(changed.json)).toEqual([])

    const full = await call({
      body: JSON.stringify(manifest({ checks: { full: true } })),
      payload: createMockPayload({ existingDocs }),
    })

    expect(full.json.diagnostics).toMatchObject({ counts: { warning: 3 }, pages: { checked: 3 }, scope: 'full' })

    // Removing a page (archived) can break links in pages this sync does not change.
    const removal = await call({
      body: JSON.stringify(
        createManifest(buildDocsManifest({ files: [index, api], sourceId: 'main-docs' })),
      ),
      payload: createMockPayload({ existingDocs }),
    })

    expect(removal.json.diagnostics).toMatchObject({ pages: { checked: 2, total: 2 }, scope: 'full' })
    expect(items(removal.json).map((item) => item.code)).toEqual([
      'unknown-theme',
      'broken_link',
      'broken_link',
      'broken_anchor',
    ])

    // A changed page that loses a heading id escalates too.
    const renamedHeading = await call({
      body: JSON.stringify(
        createManifest(
          buildDocsManifest({
            files: [index, { ...install, content: '# Install\n\n## Set up\n' }, api],
            sourceId: 'main-docs',
          }),
        ),
      ),
      payload: createMockPayload({ existingDocs }),
    })

    expect(renamedHeading.json.diagnostics).toMatchObject({ pages: { checked: 3 }, scope: 'full' })
    expect(items(renamedHeading.json)).toContainEqual(
      expect.objectContaining({
        code: 'broken_anchor',
        message:
          'Link "./guide/install.md#setup" goes to #setup on /main-docs/guide/install, but that page has no element with that id.',
        path: 'index.md',
      }),
    )
  })

  it('strict dry runs report failure; strict syncs are rejected before anything is written', async () => {
    const dryRun = await call({ body: JSON.stringify(manifest({ checks: { strict: true }, version: 2 })) })

    expect(dryRun.response.status).toBe(200)
    expect(dryRun.json.diagnostics).toMatchObject({ passed: false, scope: 'full', strict: true })
    // Under strict checks link findings are errors.
    expect(items(dryRun.json).map((item) => `${item.code}:${item.severity}`)).toEqual([
      'unknown-theme:warning',
      'broken_link:error',
      'broken_anchor:error',
    ])
    // A failing strict dry run is not recorded as a success.
    expect(dryRun.payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          errors: [{ message: 'Strict checks failed: 2 error(s) and 1 warning(s).' }],
          mode: 'dry-run',
          status: 'failed',
        }),
      }),
    )

    // Existing docs this sync would update (index.md, guide/install.md) and archive (old.md).
    const existingDocs = [
      existingDoc('index.md', '/main-docs', '# Old home\n'),
      existingDoc('guide/install.md', '/main-docs/guide/install', '# Old install\n'),
      existingDoc('old.md', '/main-docs/old', '# Old\n'),
    ]
    const payload = Object.assign(createMockPayload({ existingDocs }), { db: { updateOne: vi.fn() } })
    const sync = await call({
      body: JSON.stringify(manifest({ checks: { strict: true }, mode: 'sync', version: 2 })),
      endpointOptions: { allowWrites: true },
      payload,
    })

    expect(sync.response.status).toBe(422)
    expect(sync.json).toMatchObject({
      diagnostics: { passed: false, strict: true },
      error: {
        code: 'diagnostics_failed',
        issues: [
          expect.objectContaining({ code: 'unknown-theme', path: 'index.md', severity: 'error' }),
          expect.objectContaining({ code: 'broken_link', message: expect.stringMatching(/^line 11:49: /) }),
          expect.objectContaining({ code: 'broken_anchor' }),
        ],
        message: 'Strict checks failed: 2 error(s) and 1 warning(s) in 1 file(s). No docs were written.',
      },
      ok: false,
      syncRunId: 'docs-sync-runs-id',
    })
    // Nothing of the docs, the docs set or route claims was written ...
    for (const method of ['create', 'update', 'delete'] as const) {
      expect(payload[method]).not.toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
      expect(payload[method]).not.toHaveBeenCalledWith(
        expect.objectContaining({ collection: DEFAULT_DOCS_SETS_COLLECTION_SLUG }),
      )
      expect(payload[method]).not.toHaveBeenCalledWith(
        expect.objectContaining({ collection: DEFAULT_DOCS_ASSETS_COLLECTION_SLUG }),
      )
    }
    expect(payload.update).not.toHaveBeenCalled()
    expect(payload.delete).not.toHaveBeenCalled()
    expect(payload.db.updateOne).not.toHaveBeenCalled()
    // ... only a failed sync run that says why.
    expect(payload.create).toHaveBeenCalledWith(
      expect.objectContaining({
        collection: 'docs-sync-runs',
        data: expect.objectContaining({
          diagnostics: sync.json.diagnostics,
          errors: [{ message: 'Strict checks failed: 2 error(s) and 1 warning(s).' }],
          mode: 'sync',
          status: 'failed',
        }),
      }),
    )
  })

  it('rejects version 2 manifests without strict checks; accepts version 1 with strict checks', async () => {
    const invalid = await call({ body: JSON.stringify(manifest({ checks: { full: true }, version: 2 })) })

    expect(invalid.response.status).toBe(400)
    expect(invalid.json.error).toMatchObject({
      code: 'invalid_manifest',
      issues: [expect.objectContaining({ code: 'invalid_version', message: 'Manifest version 2 requires checks.strict: true.' })],
    })

    const v1 = await call({ body: JSON.stringify(manifest({ checks: { strict: true } })) })

    expect(v1.json.diagnostics).toMatchObject({ passed: false, strict: true })
  })

  it('contains link-check failures: odd destinations never take a sync down', async () => {
    const odd = buildDocsManifest({
      files: [
        {
          content: [
            '# Odd',
            '',
            '[`a`](\\\\[) [`b`](\\\\a%zz/x) [`c`](http://exa mple.com/) [d](<a b>) [e](%zz) [f](./%E0%A4%A.md#%zz)',
            '',
            '[`g`](//) [h](?only=query) [i](#) [j](.) [k](..)',
          ].join('\n'),
          path: 'index.md',
        },
      ],
      sourceId: 'main-docs',
    })
    const result = await call({ body: JSON.stringify(createManifest(odd)) })

    expect(result.response.status).toBe(200)
    expect(result.json.diagnostics).toMatchObject({ status: 'checked' })
    expect(items(result.json).every((item) => item.source === 'link')).toBe(true)
  })

  it('applies the docs set setting "Strict Markdown checks" to clients that know nothing about it', async () => {
    const docsSets = [{ id: 'docs-set-id', slug: 'main-docs', branch: 'main', strictChecks: true, title: 'Main Docs' }]
    // An older pmdocs: no `checks` key.
    const sync = await call({
      body: JSON.stringify(manifest({ mode: 'sync' })),
      endpointOptions: { allowWrites: true },
      payload: createMockPayload({ docsSets }),
    })

    expect(sync.response.status).toBe(422)
    expect(sync.json.error).toMatchObject({ code: 'diagnostics_failed' })

    const clean = await call({
      body: JSON.stringify(
        createManifest(
          buildDocsManifest({ files: [files[2], { content: '# Home\n\n[API](./reference/api-reference.md)\n', path: 'index.md' }], sourceId: 'main-docs' }),
        ),
      ),
      payload: createMockPayload({ docsSets }),
    })

    // reference/api-reference.md has `slug: api`, so the link written to the file is broken.
    expect(items(clean.json)).toEqual([
      expect.objectContaining({ code: 'broken_link', severity: 'error' }),
    ])

    const fixed = await call({
      body: JSON.stringify(
        createManifest({
          ...buildDocsManifest({
            files: [files[2], { content: '# Home\n\n[API](./reference/api.md) and [root](/)\n', path: 'index.md' }],
            sourceId: 'main-docs',
          }),
          mode: 'sync',
        }),
      ),
      endpointOptions: { allowWrites: true },
      payload: createMockPayload({ docsSets }),
    })

    expect(fixed.response.status).toBe(200)
    expect(fixed.json.diagnostics).toMatchObject({ counts: { error: 0, warning: 0 }, passed: true, strict: true })
    expect(fixed.payload.create).toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
  })

  it('reports when diagnostics are turned off, and rejects strict syncs then', async () => {
    const off = await call({
      body: JSON.stringify(manifest()),
      endpointOptions: { diagnostics: false },
    })

    expect(off.json.diagnostics).toMatchObject({ items: [], passed: true, status: 'disabled' })

    const strict = await call({
      body: JSON.stringify(manifest({ checks: { strict: true }, mode: 'sync' })),
      endpointOptions: { allowWrites: true, diagnostics: false },
    })

    expect(strict.response.status).toBe(422)
    expect(strict.json.diagnostics).toMatchObject({
      items: [expect.objectContaining({ code: 'diagnostics_disabled', severity: 'error', source: 'sync' })],
      status: 'disabled',
    })
  })

  it('renders with the configured renderer options (sync.diagnostics.renderer)', async () => {
    const result = await call({
      body: JSON.stringify(manifest()),
      endpointOptions: {
        diagnostics: { renderer: { themes: { callout: { extendDefaults: true, items: [{ name: 'warning', classes: 'x' }] } } } },
      },
    })

    // "warning" is now a theme of this app, so only the link findings remain.
    expect(items(result.json).map((item) => item.code)).toEqual(['broken_link', 'broken_anchor'])
  })

  describe('references across pages (:ref, set indexes, outlines)', () => {
    const cli = {
      content: [
        '# CLI',
        '',
        '::docs-table[orbit prune]{kind="options"}',
        '| Option | Summary |',
        '| --- | --- |',
        '| `--mode` | How to prune. :since[1.5] |',
        '| `--keep` | Versions to keep. |',
        '',
      ].join('\n'),
      path: 'reference/cli.md',
    }
    const guide = (body: string) => ({ content: `# Guide\n\n${body}\n`, path: 'guide.md' })
    const referenceManifest = (files: Array<{ content: string; path: string }>, overrides: Record<string, unknown> = {}) =>
      createManifest({ ...buildDocsManifest({ files, sourceId: 'main-docs' }), ...overrides })

    it('resolves a :ref to another page of the docs set; a broken one is reported like a broken link', async () => {
      const result = await call({
        body: JSON.stringify(referenceManifest([cli, guide('Set :ref[prune --mode], not :ref[orbit prune --nope].')])),
      })

      expect(result.response.status).toBe(200)
      expect(items(result.json)).toEqual([
        expect.objectContaining({
          code: 'unresolved-ref',
          column: 29,
          line: 3,
          message: expect.stringMatching(/"orbit prune --nope"/),
          path: 'guide.md',
          severity: 'warning',
        }),
      ])
    })

    it('A broken `:ref` fails a sync', async () => {
      const payload = Object.assign(createMockPayload(), { db: { updateOne: vi.fn() } })
      const sync = await call({
        body: JSON.stringify(
          referenceManifest([cli, guide('See :ref[orbit prune --nope].')], { checks: { strict: true }, mode: 'sync', version: 2 }),
        ),
        endpointOptions: { allowWrites: true },
        payload,
      })

      expect(sync.response.status).toBe(422)
      expect(sync.json).toMatchObject({
        diagnostics: { passed: false, strict: true },
        error: {
          code: 'diagnostics_failed',
          issues: [expect.objectContaining({ code: 'unresolved-ref', message: expect.stringMatching(/^line 3:5: /), path: 'guide.md' })],
        },
      })
      expect(payload.create).not.toHaveBeenCalledWith(expect.objectContaining({ collection: 'docs' }))
      expect(payload.db.updateOne).not.toHaveBeenCalled()

      // The same sync with the reference fixed goes through.
      const fixed = await call({
        body: JSON.stringify(
          referenceManifest([cli, guide('See :ref[orbit prune --mode].')], { checks: { strict: true }, mode: 'sync', version: 2 }),
        ),
        endpointOptions: { allowWrites: true },
        payload: Object.assign(createMockPayload(), { db: { updateOne: vi.fn() } }),
      })

      expect(fixed.response.status).toBe(200)
      expect(fixed.json.diagnostics).toMatchObject({ counts: { error: 0, warning: 0 }, passed: true })
    })

    it('stores each page outline (headings and entries) with the docs it writes', async () => {
      const payload = Object.assign(createMockPayload(), { db: { updateOne: vi.fn() } })
      const sync = await call({
        body: JSON.stringify(referenceManifest([cli, guide('See :ref[orbit prune --mode].')], { mode: 'sync' })),
        endpointOptions: { allowWrites: true },
        payload,
      })

      expect(sync.response.status).toBe(200)

      const written = (payload.create.mock.calls as Array<[{ collection: string; data: Record<string, unknown> }]>)
        .map(([args]) => args)
        .filter((args) => args.collection === 'docs')
      const outlineOf = (sourcePath: string) => written.find((args) => args.data.sourcePath === sourcePath)?.data.outline

      expect(outlineOf('reference/cli.md')).toEqual({
        entries: [
          expect.objectContaining({
            id: 'orbit-prune-mode',
            name: '--mode',
            key: '--mode',
            kind: 'option',
            since: '1.5',
            summary: 'How to prune. 1.5',
            table: { caption: 'orbit prune', entry: 'option', kind: 'options' },
          }),
          expect.objectContaining({ id: 'orbit-prune-keep', name: '--keep' }),
        ],
        headings: [{ id: 'cli', depth: 1, text: 'CLI' }],
        version: 1,
      })
      expect(outlineOf('guide.md')).toEqual({ entries: [], headings: [{ id: 'guide', depth: 1, text: 'Guide' }], version: 1 })
    })

    it('indexes an unchanged page a reference needs, and writes its outline only', async () => {
      // reference/cli.md was synced before outlines existed: same content, no outline.
      const existingDocs = [existingDoc('reference/cli.md', '/main-docs/reference/cli', cli.content)]
      const payload = Object.assign(createMockPayload({ existingDocs }), { db: { updateOne: vi.fn() } })
      const sync = await call({
        body: JSON.stringify(referenceManifest([cli, guide('See :ref[orbit prune --keep].')], { mode: 'sync' })),
        endpointOptions: { allowWrites: true },
        payload,
      })

      expect(sync.response.status).toBe(200)
      expect(sync.json.diagnostics).toMatchObject({ counts: { error: 0, warning: 0 }, scope: 'changed' })
      expect(payload.db.updateOne).toHaveBeenCalledWith(
        expect.objectContaining({
          id: 'doc-reference/cli.md',
          collection: 'docs',
          data: { outline: expect.objectContaining({ entries: expect.arrayContaining([expect.objectContaining({ id: 'orbit-prune-keep' })]) }) },
        }),
      )
      expect(payload.update).not.toHaveBeenCalledWith(expect.objectContaining({ id: 'doc-reference/cli.md' }))
    })

    it('checks :::index{scope="set"} as a page index, without scope or index-empty findings', async () => {
      const result = await call({
        body: JSON.stringify(
          referenceManifest([cli, guide(':::index[All options]{kind="option" scope="set"}\n:::\n\n:::index{scope="page"}\n:::')]),
        ),
      })

      expect(result.response.status).toBe(200)
      // The page-scope index of a page without entries is still reported.
      expect(items(result.json)).toEqual([expect.objectContaining({ code: 'index-empty', line: 6, severity: 'info' })])
    })
  })

  it('rejects invalid checks objects as invalid manifests', async () => {
    const result = await call({ body: JSON.stringify(manifest({ checks: { strict: 'yes' } })) })

    expect(result.response.status).toBe(400)
    expect(result.json.error).toMatchObject({
      code: 'invalid_manifest',
      issues: [expect.objectContaining({ code: 'invalid_checks', path: 'checks.strict' })],
    })
  })
})
