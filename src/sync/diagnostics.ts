/**
 * Sync diagnostics: what the server reports about the Markdown it is asked to sync, and the
 * `diagnostics` object of the sync response (contracts/README.md, "Sync diagnostics").
 *
 * Markdown and directive problems come from payload-markdown's renderer, never from pmdocs:
 * the sync endpoint renders pages headlessly and passes on what the renderer reports. pmdocs
 * adds only its own link and anchor checks (`source: 'link'`) and failures of the check itself
 * (`source: 'sync'`). Pure module: no Payload, no renderer import.
 */

export type DocsSyncDiagnosticSeverity = 'error' | 'info' | 'warning'

/**
 * One finding. `source` is the renderer's category (`code`, `directive`, `icon`, `render`,
 * `theme`, …), `link` for pmdocs link checks, or `sync` for the check itself. `line` and
 * `column` are 1-based positions in the source file (frontmatter included).
 */
export type DocsSyncDiagnostic = {
  code?: string
  column?: number
  line?: number
  message: string
  /** Docs source path; absent for findings about the whole docs set. */
  path?: string
  severity: DocsSyncDiagnosticSeverity
  source: string
}

/** Which pages a sync checked. */
export type DocsSyncDiagnosticsScope = 'changed' | 'full'

/**
 * `checked`: pages were checked. `disabled`: the server turned diagnostics off
 * (`sync.diagnostics: false`). `failed`: the check could not run (see `items`).
 */
export type DocsSyncDiagnosticsStatus = 'checked' | 'disabled' | 'failed'

export type DocsSyncDiagnosticCounts = {
  error: number
  info: number
  warning: number
}

/** The `diagnostics` object of sync responses, sync runs and failed strict syncs. */
export type DocsSyncDiagnosticsReport = {
  counts: DocsSyncDiagnosticCounts
  /** Requested checks the server did not honour (`checks.full` from a pull request). */
  ignored?: string[]
  /** Sorted by path, line and column; at most `MAX_SYNC_DIAGNOSTICS` items. */
  items: DocsSyncDiagnostic[]
  /** Items left out of `items` (counts still include them). */
  omitted: number
  pages: {
    checked: number
    total: number
    /** Pages in scope that were not checked because the render budget ran out. */
    unchecked: number
  }
  /** False exactly when strict checks apply and found a warning or error. */
  passed: boolean
  scope: DocsSyncDiagnosticsScope
  status: DocsSyncDiagnosticsStatus
  strict: boolean
  version: 1
}

/** Items kept in a report (responses and sync runs); counts are never truncated. */
export const MAX_SYNC_DIAGNOSTICS = 1000

/** Characters kept of one message (a link as written can be arbitrarily long). */
export const MAX_DIAGNOSTIC_MESSAGE_LENGTH = 300

/** Messages longer than the cap end with an ellipsis; counted in code points. */
export const capDiagnosticMessage = (message: string): string => {
  const characters = Array.from(message)

  return characters.length > MAX_DIAGNOSTIC_MESSAGE_LENGTH
    ? `${characters.slice(0, MAX_DIAGNOSTIC_MESSAGE_LENGTH - 1).join('')}…`
    : message
}

const SEVERITIES = new Set<DocsSyncDiagnosticSeverity>(['error', 'info', 'warning'])

export const isStrictFailure = (diagnostic: Pick<DocsSyncDiagnostic, 'severity'>): boolean =>
  diagnostic.severity === 'error' || diagnostic.severity === 'warning'

export const toDiagnosticSeverity = (value: unknown): DocsSyncDiagnosticSeverity =>
  SEVERITIES.has(value as DocsSyncDiagnosticSeverity)
    ? (value as DocsSyncDiagnosticSeverity)
    : 'warning'

const positionOf = (value: number | undefined): number => value ?? 0

/** Code-unit order (the same in every language), then line, column and report order. */
export const sortSyncDiagnostics = (diagnostics: DocsSyncDiagnostic[]): DocsSyncDiagnostic[] =>
  diagnostics
    .map((diagnostic, index) => ({ diagnostic, index }))
    .sort((first, second) => {
      const firstPath = first.diagnostic.path ?? ''
      const secondPath = second.diagnostic.path ?? ''

      if (firstPath !== secondPath) {
        return firstPath < secondPath ? -1 : 1
      }

      return (
        positionOf(first.diagnostic.line) - positionOf(second.diagnostic.line) ||
        positionOf(first.diagnostic.column) - positionOf(second.diagnostic.column) ||
        first.index - second.index
      )
    })
    .map(({ diagnostic }) => diagnostic)

/** Wire shape of one item: keys in a fixed order, optional keys only when set. */
const serializeDiagnostic = (diagnostic: DocsSyncDiagnostic): DocsSyncDiagnostic => ({
  ...(diagnostic.code ? { code: diagnostic.code } : {}),
  ...(diagnostic.column !== undefined ? { column: diagnostic.column } : {}),
  ...(diagnostic.line !== undefined ? { line: diagnostic.line } : {}),
  message: capDiagnosticMessage(diagnostic.message),
  ...(diagnostic.path ? { path: diagnostic.path } : {}),
  severity: diagnostic.severity,
  source: diagnostic.source,
})

export const countSyncDiagnostics = (diagnostics: DocsSyncDiagnostic[]): DocsSyncDiagnosticCounts => {
  const counts: DocsSyncDiagnosticCounts = { error: 0, info: 0, warning: 0 }

  for (const diagnostic of diagnostics) {
    counts[diagnostic.severity]++
  }

  return counts
}

/** Builds the report: sorted, counted, truncated, and the strict verdict. */
export const buildSyncDiagnosticsReport = ({
  diagnostics,
  ignored = [],
  maxItems = MAX_SYNC_DIAGNOSTICS,
  pages,
  scope,
  status,
  strict,
}: {
  diagnostics: DocsSyncDiagnostic[]
  ignored?: string[]
  maxItems?: number
  pages: { checked: number; total: number; unchecked?: number }
  scope: DocsSyncDiagnosticsScope
  status: DocsSyncDiagnosticsStatus
  strict: boolean
}): DocsSyncDiagnosticsReport => {
  const sorted = sortSyncDiagnostics(diagnostics)
  const counts = countSyncDiagnostics(sorted)

  return {
    counts,
    ...(ignored.length > 0 ? { ignored } : {}),
    items: sorted.slice(0, maxItems).map(serializeDiagnostic),
    omitted: Math.max(0, sorted.length - maxItems),
    pages: { checked: pages.checked, total: pages.total, unchecked: pages.unchecked ?? 0 },
    passed: !(strict && counts.error + counts.warning > 0),
    scope,
    status,
    strict,
    version: 1,
  }
}

/** Short summary for docs sets and the admin: counts plus the first few items. */
export type DocsSyncDiagnosticsSummary = {
  checkedAt: string
  counts: DocsSyncDiagnosticCounts
  /** The first `MAX_SUMMARY_DIAGNOSTICS` items; the sync run has the rest. */
  items: DocsSyncDiagnostic[]
  pages: { checked: number; total: number; unchecked: number }
  scope: DocsSyncDiagnosticsScope
  status: DocsSyncDiagnosticsStatus
  strict: boolean
  syncRunId?: string
  total: number
}

export const MAX_SUMMARY_DIAGNOSTICS = 20

export const summarizeSyncDiagnostics = ({
  checkedAt,
  report,
  syncRunId,
}: {
  checkedAt: Date
  report: DocsSyncDiagnosticsReport
  syncRunId?: number | string
}): DocsSyncDiagnosticsSummary => ({
  checkedAt: checkedAt.toISOString(),
  counts: report.counts,
  items: report.items.slice(0, MAX_SUMMARY_DIAGNOSTICS),
  pages: report.pages,
  scope: report.scope,
  status: report.status,
  strict: report.strict,
  ...(syncRunId !== undefined ? { syncRunId: String(syncRunId) } : {}),
  total: report.counts.error + report.counts.info + report.counts.warning,
})

/**
 * Number of source lines before the body that pages render: the frontmatter block, its
 * delimiters and the one blank line `parseDocsFrontmatter` drops after it. Renderer lines are
 * relative to the body; adding this gives the line in the file.
 */
export const countFrontmatterLines = (source: string, body: string): number => {
  const lines = (text: string) => (text === '' ? 0 : text.split(/\r\n|\r|\n/).length)
  const withoutBom = source.startsWith('﻿') ? source.slice(1) : source

  return withoutBom === body ? 0 : Math.max(0, lines(withoutBom) - lines(body))
}

/**
 * Text safe to print on a terminal: C0 and C1 control characters (ESC included) become `?`,
 * tab, CR and LF a space (C++ twin: contract::terminal_safe).
 */
export const terminalSafe = (text: string): string =>
  Array.from(text, (character) => {
    const code = character.codePointAt(0) ?? 0

    if (character === '\t' || character === '\n' || character === '\r') {
      return ' '
    }

    return code < 0x20 || (code >= 0x7f && code <= 0x9f) ? '?' : character
  }).join('')

/** `path:line:col severity code message`, the CLI's one-line form (C++ twin: contract::format_diagnostic). */
export const formatSyncDiagnostic = (diagnostic: DocsSyncDiagnostic): string => {
  const place = [
    diagnostic.path ?? '(docs set)',
    ...(diagnostic.line !== undefined ? [String(diagnostic.line)] : []),
    ...(diagnostic.line !== undefined && diagnostic.column !== undefined
      ? [String(diagnostic.column)]
      : []),
  ].join(':')

  return terminalSafe(`${place} ${diagnostic.severity} ${diagnostic.code ?? diagnostic.source} ${diagnostic.message}`)
}
