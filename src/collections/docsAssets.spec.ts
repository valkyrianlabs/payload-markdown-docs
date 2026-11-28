import type { Field } from 'payload'

import { describe, expect, it } from 'vitest'

import { DEFAULT_MAX_DOCS_FILE_BYTES, DEFAULT_MAX_DOCS_TOTAL_BYTES } from '../constants.js'
import { createDocsAssetsCollection } from './docsAssets.js'

describe('docs assets collection', () => {
  // Payload's own default for a textarea is 40,000 characters. A skill reference file of
  // 70 KB passed manifest validation and then failed the whole sync at apply time.
  it('stores any asset the manifest validator accepts', () => {
    const collection = createDocsAssetsCollection({ slug: 'payload-markdown-docs-assets' })
    const content = collection.fields.find(
      (field: Field): field is Extract<Field, { type: 'textarea' }> =>
        'name' in field && field.name === 'content' && field.type === 'textarea',
    )

    expect(content).toBeDefined()
    expect(content?.maxLength).toBeGreaterThanOrEqual(DEFAULT_MAX_DOCS_FILE_BYTES)
    expect(content?.maxLength).toBe(DEFAULT_MAX_DOCS_TOTAL_BYTES)
  })
})
