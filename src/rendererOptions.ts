import type { PayloadMarkdownDocsRendererOptions } from './types.js'

/**
 * Flattens renderer options into the props/config object payload-markdown takes: `rendererProps`
 * first, then the named options that are set. `markdown` never comes from here (the caller sets
 * it), and undefined values are dropped so they cannot hide plugin defaults.
 */
export const toMarkdownRendererOptions = (
  options: PayloadMarkdownDocsRendererOptions | undefined,
): Record<string, unknown> => {
  if (!options) {
    return {}
  }

  const { code, overrides, palettes, rendererProps, themes } = options
  const { markdown: _markdown, ...passthrough } = rendererProps ?? {}
  const named = { code, overrides, palettes, themes }

  return {
    ...passthrough,
    ...Object.fromEntries(Object.entries(named).filter(([, value]) => value !== undefined)),
  }
}
