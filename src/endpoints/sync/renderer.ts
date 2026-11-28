/**
 * payload-markdown's headless render entry (`payload-markdown/render`: plain Node, no CSS or
 * React) under whichever package name the app installed. Each import sits in its own `try`
 * block on purpose; see src/next/payloadMarkdownServer.ts.
 */

/** The subset of `payload-markdown/render` the sync checks use. */
export type PayloadMarkdownRenderModule = {
  extractHeadingAnchors: (markdown: string) => Array<{ depth: number; id: string; text: string }>
  renderMarkdown: (
    markdown: string,
    config?: Record<string, unknown>,
  ) => Promise<{
    diagnostics: Array<{
      code?: string
      column?: number
      line?: number
      message: string
      severity: string
      source: string
    }>
    errors: string[]
    headings: Array<{ depth: number; id: string; text: string }>
    links: Array<{ kind: string; url: string }>
  } & Record<string, unknown>>
}

let loaded: Promise<PayloadMarkdownRenderModule> | undefined

const isRenderModule = (value: unknown): value is PayloadMarkdownRenderModule =>
  typeof value === 'object' &&
  value !== null &&
  typeof (value as PayloadMarkdownRenderModule).renderMarkdown === 'function' &&
  typeof (value as PayloadMarkdownRenderModule).extractHeadingAnchors === 'function'

const load = async (): Promise<PayloadMarkdownRenderModule> => {
  let preferredError: unknown

  try {
    const module: unknown = await import('payload-markdown/render')

    if (isRenderModule(module)) {
      return module
    }

    preferredError = new Error('payload-markdown/render lacks renderMarkdown or extractHeadingAnchors.')
  } catch (error) {
    preferredError = error
  }

  try {
    const module: unknown = await import('@valkyrianlabs/payload-markdown/render')

    if (isRenderModule(module)) {
      return module
    }

    throw new Error('@valkyrianlabs/payload-markdown/render lacks renderMarkdown or extractHeadingAnchors.')
  } catch (error) {
    throw new AggregateError(
      [preferredError, error],
      'payload-markdown-docs checks docs with payload-markdown/render (payload-markdown 1.8.1 or later): install payload-markdown (or @valkyrianlabs/payload-markdown).',
      { cause: preferredError },
    )
  }
}

export const loadPayloadMarkdownRender = (): Promise<PayloadMarkdownRenderModule> => {
  loaded ??= load().catch((error: unknown) => {
    loaded = undefined
    throw error
  })

  return loaded
}
