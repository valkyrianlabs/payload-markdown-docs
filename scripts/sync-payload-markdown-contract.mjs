#!/usr/bin/env node
/**
 * Vendors payload-markdown's published contract files into contracts/payload-markdown/.
 *
 * `pmdocs facts` reads docs-table bindings with payload-markdown's grammar: the
 * directive spec is embedded in the native binary at build time, and the
 * docs-table vectors are its acceptance test (cli/tests/docs_table_tests.cpp).
 * Both come from the payload-markdown package (`dist/directive-spec.json` and
 * `dist/docs-table-vectors.json`, exported as `payload-markdown/directive-spec.json`
 * and `payload-markdown/docs-table-vectors.json`, since 1.9.1).
 *
 *   node scripts/sync-payload-markdown-contract.mjs           copy from node_modules
 *   node scripts/sync-payload-markdown-contract.mjs --check   fail when the copy drifted
 *
 * The copy is byte for byte.
 */
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

import { installedPackageDir, REPO_ROOT } from './sync-payload-markdown-skill.mjs'

export const VENDORED_CONTRACT_DIR = path.join(REPO_ROOT, 'contracts', 'payload-markdown')
export const CONTRACT_FILES = ['directive-spec.json', 'docs-table-vectors.json']

/** Differences between the installed package's contract files and the vendored copy (empty when in sync). */
export function contractDrift({ packageDir = installedPackageDir(), vendoredDir = VENDORED_CONTRACT_DIR } = {}) {
  const drift = []

  for (const file of CONTRACT_FILES) {
    const source = path.join(packageDir, 'dist', file)
    const vendored = path.join(vendoredDir, file)

    if (!fs.existsSync(source)) {
      drift.push(`not published by the installed payload-markdown: ${file} (payload-markdown 1.9.1 or later publishes it)`)
    } else if (!fs.existsSync(vendored)) {
      drift.push(`missing: ${file}`)
    } else if (!fs.readFileSync(source).equals(fs.readFileSync(vendored))) {
      drift.push(`changed: ${file}`)
    }
  }

  return drift
}

export function syncContract({ packageDir = installedPackageDir(), vendoredDir = VENDORED_CONTRACT_DIR } = {}) {
  for (const file of CONTRACT_FILES) {
    const source = path.join(packageDir, 'dist', file)

    if (!fs.existsSync(source)) {
      throw new Error(`The installed payload-markdown does not publish ${file}; payload-markdown 1.9.1 or later does.`)
    }
  }

  fs.mkdirSync(vendoredDir, { recursive: true })

  for (const file of CONTRACT_FILES) {
    fs.copyFileSync(path.join(packageDir, 'dist', file), path.join(vendoredDir, file))
  }
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)

if (isMain) {
  const packageDir = installedPackageDir()
  const { version } = JSON.parse(fs.readFileSync(path.join(packageDir, 'package.json'), 'utf8'))

  if (process.argv.includes('--check')) {
    const drift = contractDrift({ packageDir })

    if (drift.length > 0) {
      console.error(
        `contracts/payload-markdown differs from payload-markdown ${version}:\n${drift.map((line) => `  ${line}`).join('\n')}\n` +
          'Run `node scripts/sync-payload-markdown-contract.mjs` and commit the result.',
      )
      process.exit(1)
    }

    console.log(`contracts/payload-markdown matches payload-markdown ${version}`)
  } else {
    syncContract({ packageDir })
    console.log(`contracts/payload-markdown synced from payload-markdown ${version}`)
  }
}
