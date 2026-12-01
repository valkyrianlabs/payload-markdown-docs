import type { CSSProperties, ReactNode } from 'react'

import type { PayloadMarkdownDocsRendererOptions } from '../types.js'
import type { PayloadMarkdownDocsRailOptions } from './chrome.js'
import type {
  PayloadMarkdownDocsHeroImage,
  PayloadMarkdownDocsSidebarItem,
  ResolvedPayloadMarkdownDocsRecord,
  ResolvedPayloadMarkdownDocsRoute,
  ResolvedPayloadMarkdownDocsSet,
} from './types.js'

import { DEFAULT_DOCS_COLLECTION_SLUG } from '../constants.js'
import { loadPayloadMarkdownRender } from '../endpoints/sync/renderer.js'
import { toMarkdownRendererOptions } from '../rendererOptions.js'
import { rewritePayloadMarkdownDocsLinks } from '../routing/docsLinks.js'
import {
  getPayloadMarkdownDocsBreadcrumbs,
  getPayloadMarkdownDocsPagination,
  getPayloadMarkdownDocsRail,
  PayloadMarkdownDocsBreadcrumbs,
  PayloadMarkdownDocsPagination,
  PayloadMarkdownDocsRail,
} from './chrome.js'
import { loadPayloadMarkdownServer } from './payloadMarkdownServer.js'
import { createPayloadMarkdownDocsRefResolver, expandPayloadMarkdownDocsSetIndexes } from './references.js'

export { rewritePayloadMarkdownDocsLinks }

export type PayloadMarkdownDocsPageProps = {
  collectionSlug?: string
  /**
   * Resolve `:ref` to other pages and expand `:::index{scope="set"}` from the outlines the route
   * adapter loaded (`resolved.references`). A `resolve.ref` in `rendererProps` is asked for what
   * pmdocs does not resolve. Default `true`.
   */
  references?: boolean
  /**
   * Breadcrumbs above the page (docs set, folders, page). Left unset, the page defers to the host:
   * none with `renderSidebar={false}` (the host layout owns the navigation), and otherwise hidden
   * when the host layout has breadcrumbs of its own. `true` always renders, `false` never.
   */
  renderBreadcrumbs?: boolean
  /**
   * Previous and next page links below the page, in sidebar order. Left unset, the page defers to
   * the host the same way as `renderBreadcrumbs`. `true` always renders, `false` never.
   */
  renderPagination?: boolean
  /**
   * The "On this page" rail (headings and reference entries) beside the page on wide screens.
   * Default `true`; pass options to change what it lists.
   */
  renderRail?: boolean | PayloadMarkdownDocsRailOptions
  renderSidebar?: boolean
  resolved: ResolvedPayloadMarkdownDocsRoute
} & PayloadMarkdownDocsRendererOptions

const cx = (...values: (false | null | string | undefined)[]): string =>
  values.filter(Boolean).join(' ')

const docsLayoutStyles = `
[data-payload-markdown-docs-layout] {
  display: grid;
  gap: 2.5rem;
  grid-template-columns: minmax(0, 1fr);
}

@media (min-width: 1024px) {
  [data-payload-markdown-docs-layout="with-sidebar"] {
    grid-template-columns: 16rem minmax(0, 1fr);
  }
}

[data-payload-markdown-docs-rail-column] {
  display: none;
}

@media (min-width: 1280px) {
  [data-payload-markdown-docs-layout="with-sidebar"][data-payload-markdown-docs-has-rail] {
    grid-template-columns: 16rem minmax(0, 1fr) 14rem;
  }

  [data-payload-markdown-docs-layout="default"][data-payload-markdown-docs-has-rail] {
    grid-template-columns: minmax(0, 1fr) 14rem;
  }

  [data-payload-markdown-docs-rail-column] {
    display: block;
  }

  /* The rail is the page's table of contents at this width: an in-page ::toc would repeat it.
     Below it (no rail) the ::toc shows as written. */
  [data-payload-markdown-docs-has-rail] [data-directive="toc"] {
    display: none;
  }
}

/* Breadcrumbs and previous / next that the page drew by default ("auto") give way to the host
   layout's own, so a page never shows either twice. Asked for by prop, they always show. */
body:has(:is(nav[aria-label*="breadcrumb" i], [data-payload-markdown-docs-host~="breadcrumbs"]):not([data-payload-markdown-docs-breadcrumbs]))
  [data-payload-markdown-docs-breadcrumbs="auto"],
body:has(:is(nav[aria-label*="pagination" i], nav[aria-label*="previous" i], [data-payload-markdown-docs-host~="pagination"]):not([data-payload-markdown-docs-pagination]))
  [data-payload-markdown-docs-pagination="auto"],
body:has(a:is([rel~="prev"], [rel~="next"]):not([data-payload-markdown-docs-pagination] a))
  [data-payload-markdown-docs-pagination="auto"] {
  display: none !important;
}
`

const getDocsLayoutStyle = (hasHero: boolean): CSSProperties =>
  hasHero
    ? {}
    : {
        marginTop: '6rem',
      }

const renderSidebarItems = (
  items: PayloadMarkdownDocsSidebarItem[],
  activeRoute: string,
  depth = 0,
): ReactNode => {
  if (items.length === 0) {
    return null
  }

  return (
    <ul
      className={cx(depth === 0 ? 'space-y-1' : 'ml-3 mt-1 space-y-1 border-l border-border pl-3')}
    >
      {items.map((item) => {
        const isActive = item.route === activeRoute
        const labelClassName = cx(
          'block rounded-lg px-3 py-2 text-sm leading-5 transition-colors',
          item.route
            ? isActive
              ? 'bg-cyan-400/10 text-cyan-200'
              : 'text-foreground/70 hover:bg-white/[0.04] hover:text-foreground'
            : 'text-foreground/55',
        )

        return (
          <li key={item.route ?? item.sourcePath}>
            {item.route ? (
              <a className={labelClassName} href={item.route}>
                {item.label}
              </a>
            ) : (
              <span className={labelClassName}>{item.label}</span>
            )}
            {item.children ? renderSidebarItems(item.children, activeRoute, depth + 1) : null}
          </li>
        )
      })}
    </ul>
  )
}

type ResolvedDocsPage = Extract<ResolvedPayloadMarkdownDocsRoute, { type: 'doc' | 'docsSetIndex' }>

type HostResolve = { ref?: (target: string) => unknown } & Record<string, unknown>

/** The Markdown a docs page renders: links rewritten, then set indexes expanded (their links are final routes). */
const toPageMarkdown = ({
  markdown,
  references,
  resolved,
}: {
  markdown: string
  references: boolean
  resolved: ResolvedDocsPage
}): string => {
  const rewritten = rewritePayloadMarkdownDocsLinks({ doc: resolved.doc, docsSet: resolved.docsSet, markdown })

  return references ? expandPayloadMarkdownDocsSetIndexes(resolved, rewritten) : rewritten
}

const renderMarkdown = async ({
  collectionSlug,
  markdown,
  references,
  renderer,
  resolved,
}: {
  collectionSlug: string
  markdown: string
  references: boolean
  renderer: PayloadMarkdownDocsRendererOptions
  resolved: ResolvedDocsPage
}): Promise<ReactNode> => {
  if (!markdown.trim()) {
    return null
  }

  const { MarkdownRenderer } = await loadPayloadMarkdownServer()
  const options = toMarkdownRendererOptions(renderer)
  const hostResolve = options.resolve as HostResolve | undefined
  const pmdocsRef = references ? createPayloadMarkdownDocsRefResolver(resolved) : undefined
  const resolve =
    pmdocsRef && resolved.references
      ? {
          ...hostResolve,
          ref: (target: string) =>
            Promise.resolve(pmdocsRef(target) ?? (hostResolve?.ref ? hostResolve.ref(target) : undefined)),
        }
      : hostResolve

  return MarkdownRenderer({
    className: 'min-w-0',
    collectionSlug,
    scope: 'field',
    size: 'md',
    variant: 'docs',
    wrapperClassName: 'min-w-0',
    // Typed loosely (either payload-markdown package name may be installed); forwarded as is.
    ...(options as object),
    ...(resolve ? { resolve } : {}),
    markdown,
  } as Parameters<typeof MarkdownRenderer>[0])
}

/** Headings for the rail when the page has no stored outline (synced before 1.5, or checks off). */
const deriveHeadings = async (markdown: string): Promise<Array<{ depth: number; id: string; text: string }>> => {
  if (!markdown.trim()) {
    return []
  }

  const loaded = await loadPayloadMarkdownRender()

  if (!loaded.ok) {
    return []
  }

  try {
    return loaded.module.extractHeadingAnchors(markdown)
  } catch {
    return []
  }
}

const isIndexDoc = (doc?: ResolvedPayloadMarkdownDocsRecord): boolean => {
  if (!doc) {
    return false
  }

  const sourcePath = doc.sourcePath.toLowerCase()

  return sourcePath === 'index.md' || sourcePath.endsWith('/index.md')
}

const shouldRenderGeneratedHeader = (doc?: ResolvedPayloadMarkdownDocsRecord): boolean =>
  !doc?.content?.trim() || !isIndexDoc(doc)

const DocsHeader = ({
  doc,
  docsSet,
}: {
  doc?: ResolvedPayloadMarkdownDocsRecord
  docsSet: ResolvedPayloadMarkdownDocsSet
}) => {
  const description = doc?.description ?? docsSet.description
  const title = doc?.title ?? docsSet.title

  return (
    <header className="mb-10 border-b border-border pb-8">
      <h1 className="text-4xl font-semibold tracking-tight text-foreground md:text-5xl">{title}</h1>
      {description ? (
        <p className="mt-4 max-w-3xl text-lg leading-8 text-foreground/70">{description}</p>
      ) : null}
    </header>
  )
}

const DocsHero = ({
  heroImage,
  title,
}: {
  heroImage?: PayloadMarkdownDocsHeroImage
  title: string
}) => {
  if (!heroImage) {
    return null
  }

  return (
    <figure
      className="mb-10 overflow-hidden rounded-xl border border-border bg-white/[0.03]"
      data-payload-markdown-docs-hero
      style={{
        borderRadius: '0.75rem',
        marginBottom: '2.5rem',
        overflow: 'hidden',
      }}
    >
      <img
        alt={heroImage.alt ?? title}
        className="block h-auto w-full"
        height={heroImage.height}
        src={heroImage.url}
        style={{
          display: 'block',
          height: 'auto',
          width: '100%',
        }}
        width={heroImage.width}
      />
    </figure>
  )
}

export const PayloadMarkdownDocsPage = async ({
  code,
  collectionSlug = DEFAULT_DOCS_COLLECTION_SLUG,
  overrides,
  palettes,
  references = true,
  renderBreadcrumbs,
  rendererProps,
  renderPagination,
  renderRail = true,
  renderSidebar = true,
  resolved,
  themes,
}: PayloadMarkdownDocsPageProps) => {
  if (resolved.type === 'docsGroupIndex') {
    return (
      <main
        className="min-h-screen bg-background text-foreground"
        data-payload-markdown-docs-route={resolved.route}
      >
        <div
          className="mx-auto w-full max-w-6xl px-6 py-14 lg:px-8"
          style={getDocsLayoutStyle(false)}
        >
          <header className="mb-10 border-b border-border pb-8">
            <p className="mb-3 text-sm font-medium uppercase tracking-wide text-cyan-300">Docs</p>
            <h1 className="text-4xl font-semibold tracking-tight md:text-5xl">
              {resolved.group.navTitle ?? resolved.group.title}
            </h1>
            {resolved.group.description ? (
              <p className="mt-4 max-w-3xl text-lg leading-8 text-foreground/70">
                {resolved.group.description}
              </p>
            ) : null}
          </header>
          {resolved.childGroups.length > 0 || resolved.docsSets.length > 0 ? (
            <nav aria-label="Docs groups and sets">
              <ul className="grid gap-4 sm:grid-cols-2 lg:grid-cols-3">
                {resolved.childGroups.map((group) => (
                  <li key={group.id}>
                    <a
                      className="block rounded-xl border border-border bg-white/[0.03] p-5 transition-colors hover:bg-white/[0.06]"
                      href={group.routePath}
                    >
                      <span className="text-base font-semibold text-foreground">
                        {group.navTitle ?? group.title}
                      </span>
                      {group.description ? (
                        <span className="mt-2 block text-sm leading-6 text-foreground/65">
                          {group.description}
                        </span>
                      ) : null}
                    </a>
                  </li>
                ))}
                {resolved.docsSets.map((docsSet) => (
                  <li key={docsSet.id}>
                    <div className="rounded-xl border border-border bg-white/[0.03] p-5 transition-colors hover:bg-white/[0.06]">
                      <a
                        className="block"
                        href={
                          docsSet.routeMode === 'product-nested'
                            ? docsSet.productRoute
                            : docsSet.routeBase
                        }
                      >
                        <span className="text-base font-semibold text-foreground">
                          {docsSet.navTitle ?? docsSet.title}
                        </span>
                        {docsSet.description ? (
                          <span className="mt-2 block text-sm leading-6 text-foreground/65">
                            {docsSet.description}
                          </span>
                        ) : null}
                      </a>
                      {docsSet.routeMode === 'product-nested' ? (
                        <a
                          className="mt-4 inline-flex text-sm font-medium text-cyan-300 hover:text-cyan-200"
                          href={docsSet.routeBase}
                        >
                          Documentation
                        </a>
                      ) : null}
                    </div>
                  </li>
                ))}
              </ul>
            </nav>
          ) : null}
        </div>
      </main>
    )
  }

  const pageMarkdown = resolved.doc?.content?.trim()
    ? toPageMarkdown({ markdown: resolved.doc.content, references, resolved })
    : ''
  const markdown = await renderMarkdown({
    collectionSlug,
    markdown: pageMarkdown,
    references,
    renderer: { code, overrides, palettes, rendererProps, themes },
    resolved,
  })
  const hasHero = Boolean(resolved.doc?.heroImage)
  const hasSidebar = renderSidebar && resolved.sidebar.length > 0
  const renderGeneratedHeader = shouldRenderGeneratedHeader(resolved.doc)
  // A host that turns the sidebar off draws the docs navigation in its own layout, breadcrumbs and
  // previous / next included: the page adds them only when asked to by prop.
  const showBreadcrumbs = renderBreadcrumbs ?? renderSidebar
  const showPagination = renderPagination ?? renderSidebar
  const breadcrumbs = showBreadcrumbs ? getPayloadMarkdownDocsBreadcrumbs(resolved) : []
  const pagination = showPagination ? getPayloadMarkdownDocsPagination(resolved) : {}
  const rail =
    renderRail === false
      ? undefined
      : getPayloadMarkdownDocsRail(
          resolved.doc?.outline ?? { entries: [], headings: await deriveHeadings(pageMarkdown) },
          renderRail === true ? {} : renderRail,
        )
  const hasRail = Boolean(rail && (rail.headings.length > 0 || rail.entries.length > 0))

  return (
    <main
      className="min-h-screen bg-background text-foreground"
      data-payload-markdown-docs-route={resolved.route}
    >
      <style>{docsLayoutStyles}</style>
      <div
        className="mx-auto w-full max-w-7xl px-6 py-10 lg:px-8"
        data-payload-markdown-docs-layout={hasSidebar ? 'with-sidebar' : 'default'}
        {...(hasRail ? { 'data-payload-markdown-docs-has-rail': '' } : {})}
        style={getDocsLayoutStyle(hasHero)}
      >
        {hasSidebar ? (
          <aside
            className="lg:sticky lg:top-8 lg:self-start"
            style={{
              alignSelf: 'start',
            }}
          >
            <nav
              aria-label="Docs navigation"
              className="rounded-xl border border-border bg-white/[0.03] p-3"
            >
              {renderSidebarItems(resolved.sidebar, resolved.route)}
            </nav>
          </aside>
        ) : null}
        <article className="min-w-0 max-w-4xl">
          <PayloadMarkdownDocsBreadcrumbs items={breadcrumbs} yieldToHost={renderBreadcrumbs === undefined} />
          <DocsHero
            heroImage={resolved.doc?.heroImage}
            title={resolved.doc?.title ?? resolved.docsSet.title}
          />
          {renderGeneratedHeader ? (
            <DocsHeader doc={resolved.doc} docsSet={resolved.docsSet} />
          ) : null}
          {markdown}
          <PayloadMarkdownDocsPagination {...pagination} yieldToHost={renderPagination === undefined} />
        </article>
        {rail && hasRail ? (
          <aside
            className="lg:sticky lg:top-8 lg:self-start"
            data-payload-markdown-docs-rail-column
            style={{ alignSelf: 'start', position: 'sticky', top: '2rem' }}
          >
            <PayloadMarkdownDocsRail data={rail} />
          </aside>
        ) : null}
      </div>
    </main>
  )
}
