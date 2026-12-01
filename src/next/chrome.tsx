/**
 * Reference page chrome for docs pages: breadcrumbs and previous / next from the sidebar, and a
 * right-hand rail ("On this page") from the page's headings and reference entries. Each part is
 * a pure helper plus a small server component, so hosts can render the parts they want in their
 * own layout. Revealing a collapsed reference-table row named by the URL hash (a rail link, a
 * `:ref` from another page) is payload-markdown's client behaviour (1.9 and later), on load and
 * on `hashchange`; nothing here needs client code.
 */
import type { ReactNode } from 'react'

import type { DocsOutline, DocsOutlineEntry, DocsOutlineHeading } from '../references/outline.js'
import type {
  PayloadMarkdownDocsSidebarItem,
  ResolvedPayloadMarkdownDocsRoute,
} from './types.js'

type ResolvedDocsPage = Extract<ResolvedPayloadMarkdownDocsRoute, { type: 'doc' | 'docsSetIndex' }>

export type PayloadMarkdownDocsPageLink = {
  label: string
  route: string
}

export type PayloadMarkdownDocsBreadcrumb = {
  label: string
  /** Absent for a folder without an index page. */
  route?: string
}

const cx = (...values: (false | null | string | undefined)[]): string => values.filter(Boolean).join(' ')

/** Sidebar pages (items with a route) in reading order: depth first, as the sidebar shows them. */
export const flattenPayloadMarkdownDocsSidebar = (
  items: PayloadMarkdownDocsSidebarItem[],
): Array<{ depth: number } & PayloadMarkdownDocsPageLink> =>
  items.flatMap((item) => [
    ...(item.route && !item.hidden ? [{ depth: item.depth, label: item.label, route: item.route }] : []),
    ...flattenPayloadMarkdownDocsSidebar(item.children ?? []),
  ])

const findTrail = (
  items: PayloadMarkdownDocsSidebarItem[],
  route: string,
): PayloadMarkdownDocsSidebarItem[] | undefined => {
  for (const item of items) {
    if (item.route === route) {
      return [item]
    }

    const below = findTrail(item.children ?? [], route)

    if (below) {
      return [item, ...below]
    }
  }

  return undefined
}

/**
 * Where the page sits: the docs set, then the sidebar folders above the page (the page itself is
 * its heading, so it is not repeated). Empty on the docs set's own index page.
 */
export const getPayloadMarkdownDocsBreadcrumbs = (resolved: ResolvedDocsPage): PayloadMarkdownDocsBreadcrumb[] => {
  const root = resolved.docsSet.routeBase
  const route = resolved.doc?.route ?? resolved.route

  if (resolved.type === 'docsSetIndex' || route === root) {
    return []
  }

  const trail = findTrail(resolved.sidebar, route) ?? []

  return [
    { label: resolved.docsSet.navTitle ?? resolved.docsSet.title, route: root },
    ...trail
      .slice(0, -1)
      .filter((item) => item.route !== root)
      .map((item) => ({ label: item.label, ...(item.route ? { route: item.route } : {}) })),
  ]
}

/** The pages before and after this one in sidebar order. */
export const getPayloadMarkdownDocsPagination = (
  resolved: ResolvedDocsPage,
): { next?: PayloadMarkdownDocsPageLink; previous?: PayloadMarkdownDocsPageLink } => {
  const pages = flattenPayloadMarkdownDocsSidebar(resolved.sidebar)
  const route = resolved.doc?.route ?? resolved.route
  const index = pages.findIndex((page) => page.route === route)

  if (index < 0) {
    return {}
  }

  const toLink = (page: (typeof pages)[number] | undefined) => (page ? { label: page.label, route: page.route } : undefined)
  const previous = toLink(pages[index - 1])
  const next = toLink(pages[index + 1])

  return { ...(next ? { next } : {}), ...(previous ? { previous } : {}) }
}

export type PayloadMarkdownDocsRailOptions = {
  /** List the page's reference entries below the headings. Default true. */
  entries?: boolean
  /** Deepest heading level listed. Default 3. */
  maxDepth?: number
  /** Shallowest heading level listed. Default 2 (the page title is not listed). */
  minDepth?: number
}

export type PayloadMarkdownDocsRailGroup = {
  caption?: string
  entries: Array<Pick<DocsOutlineEntry, 'id' | 'kind' | 'name' | 'summary'>>
}

export type PayloadMarkdownDocsRailData = {
  entries: PayloadMarkdownDocsRailGroup[]
  headings: DocsOutlineHeading[]
}

/** Rail contents from an outline (or headings the page derived when it has no stored outline). */
export const getPayloadMarkdownDocsRail = (
  outline: Partial<Pick<DocsOutline, 'entries'>> & Pick<DocsOutline, 'headings'>,
  { entries = true, maxDepth = 3, minDepth = 2 }: PayloadMarkdownDocsRailOptions = {},
): PayloadMarkdownDocsRailData => {
  const groups: PayloadMarkdownDocsRailGroup[] = []

  if (entries) {
    const byTable = new Map<string, PayloadMarkdownDocsRailGroup>()

    // Top-level entries only: options of a command, or keys of a tree, are reached from their row.
    for (const entry of (outline.entries ?? []).filter((candidate) => candidate.depth === 0)) {
      const key = entry.table ? `${entry.table.id ?? ''}\u0000${entry.table.caption ?? ''}\u0000${entry.table.kind}` : ''
      let group = byTable.get(key)

      if (!group) {
        group = { ...(entry.table?.caption ? { caption: entry.table.caption } : {}), entries: [] }
        byTable.set(key, group)
        groups.push(group)
      }

      group.entries.push({ id: entry.id, name: entry.name, kind: entry.kind, ...(entry.summary ? { summary: entry.summary } : {}) })
    }
  }

  return {
    entries: groups,
    headings: outline.headings.filter((heading) => heading.depth >= minDepth && heading.depth <= maxDepth),
  }
}

/**
 * `yieldToHost` marks the element as one the page drew by default (not asked for by prop): the page
 * styles hide it when the host layout has its own breadcrumbs / previous and next links.
 */
const hostAware = (yieldToHost: boolean | undefined): 'auto' | true => (yieldToHost ? 'auto' : true)

export const PayloadMarkdownDocsBreadcrumbs = ({
  className,
  items,
  yieldToHost,
}: {
  className?: string
  items: PayloadMarkdownDocsBreadcrumb[]
  /** Hide when the host layout renders breadcrumbs of its own. */
  yieldToHost?: boolean
}): ReactNode => {
  if (items.length === 0) {
    return null
  }

  return (
    <nav aria-label="Breadcrumb" className={cx('mb-6 text-sm text-foreground/60', className)} data-payload-markdown-docs-breadcrumbs={hostAware(yieldToHost)}>
      <ol style={{ display: 'flex', flexWrap: 'wrap', gap: '0.25rem 0.5rem', listStyle: 'none', margin: 0, padding: 0 }}>
        {items.map((item, index) => (
          <li key={`${index}:${item.label}`} style={{ alignItems: 'center', display: 'inline-flex', gap: '0.5rem' }}>
            {index > 0 ? <span aria-hidden="true">/</span> : null}
            {item.route ? (
              <a className="hover:text-foreground" href={item.route}>
                {item.label}
              </a>
            ) : (
              <span>{item.label}</span>
            )}
          </li>
        ))}
      </ol>
    </nav>
  )
}

export const PayloadMarkdownDocsPagination = ({
  className,
  next,
  previous,
  yieldToHost,
}: {
  className?: string
  next?: PayloadMarkdownDocsPageLink
  previous?: PayloadMarkdownDocsPageLink
  /** Hide when the host layout renders previous / next links of its own. */
  yieldToHost?: boolean
}): ReactNode => {
  if (!next && !previous) {
    return null
  }

  const cardClassName =
    'block rounded-xl border border-border bg-white/[0.03] px-4 py-3 transition-colors hover:bg-white/[0.06]'

  return (
    <nav
      aria-label="Previous and next pages"
      className={cx('mt-12 border-t border-border pt-6', className)}
      data-payload-markdown-docs-pagination={hostAware(yieldToHost)}
      style={{ display: 'grid', gap: '1rem', gridTemplateColumns: 'repeat(auto-fit, minmax(12rem, 1fr))' }}
    >
      {previous ? (
        <a className={cardClassName} href={previous.route} rel="prev">
          <span className="block text-xs uppercase tracking-wide text-foreground/50">Previous</span>
          <span className="mt-1 block font-medium text-foreground">{previous.label}</span>
        </a>
      ) : (
        <span />
      )}
      {next ? (
        <a className={cardClassName} href={next.route} rel="next" style={{ textAlign: 'right' }}>
          <span className="block text-xs uppercase tracking-wide text-foreground/50">Next</span>
          <span className="mt-1 block font-medium text-foreground">{next.label}</span>
        </a>
      ) : null}
    </nav>
  )
}

/** Entry groups longer than this start collapsed in the rail. */
const OPEN_ENTRY_LIMIT = 12

export const PayloadMarkdownDocsRail = ({
  className,
  data,
  title = 'On this page',
}: {
  className?: string
  data: PayloadMarkdownDocsRailData
  title?: string
}): ReactNode => {
  if (data.headings.length === 0 && data.entries.length === 0) {
    return null
  }

  const minDepth = Math.min(...data.headings.map((heading) => heading.depth))

  return (
    <nav aria-label={title} className={cx('text-sm', className)} data-payload-markdown-docs-rail>
      <p className="mb-3 text-xs font-semibold uppercase tracking-wide text-foreground/55">{title}</p>
      {data.headings.length > 0 ? (
        <ul style={{ display: 'grid', gap: '0.375rem', listStyle: 'none', margin: 0, padding: 0 }}>
          {data.headings.map((heading) => (
            <li key={heading.id} style={{ paddingLeft: `${(heading.depth - minDepth) * 0.75}rem` }}>
              <a className="text-foreground/65 hover:text-foreground" href={`#${heading.id}`}>
                {heading.text}
              </a>
            </li>
          ))}
        </ul>
      ) : null}
      {data.entries.map((group, index) => (
        <details
          className="mt-4"
          data-payload-markdown-docs-rail-entries
          key={`${index}:${group.caption ?? ''}`}
          open={group.entries.length <= OPEN_ENTRY_LIMIT}
        >
          <summary className="cursor-pointer text-xs font-semibold uppercase tracking-wide text-foreground/55">
            {group.caption ?? 'Reference'}
          </summary>
          <ul style={{ display: 'grid', gap: '0.25rem', listStyle: 'none', margin: '0.5rem 0 0', padding: 0 }}>
            {group.entries.map((entry) => (
              <li key={entry.id}>
                <a
                  className="text-foreground/65 hover:text-foreground"
                  data-kind={entry.kind}
                  href={`#${entry.id}`}
                  {...(entry.summary ? { title: entry.summary } : {})}
                >
                  <code>{entry.name}</code>
                </a>
              </li>
            ))}
          </ul>
        </details>
      ))}
    </nav>
  )
}
