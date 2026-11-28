import { readdir, readFile } from 'node:fs/promises'
import { basename, join } from 'node:path'
import { homedir } from 'node:os'
import type { App } from '../types/full-desktop/ListApps.ts'
import type { Window } from '../types/full-desktop/Window.ts'
import type { Deps } from './windows.ts'
import { listWindowEntries, queryDisplays } from './windows.ts'
import type { SpawnFn } from './sys.ts'

/** A parsed `[Desktop Entry]` for a launchable application. */
export type DesktopEntry = {
  /** Desktop file basename without the `.desktop` extension. */
  id: string
  name: string
  exec: string
  startupWmClass?: string
  file: string
}

export function desktopAppDirs(env: NodeJS.ProcessEnv = process.env): Array<string> {
  const dirs: Array<string> = []
  const dataHome = env.XDG_DATA_HOME || join(homedir(), '.local', 'share')
  dirs.push(join(dataHome, 'applications'))
  const dataDirs = env.XDG_DATA_DIRS || '/usr/local/share:/usr/share'
  for (const dir of dataDirs.split(':')) {
    if (dir) dirs.push(join(dir, 'applications'))
  }
  return [...new Set(dirs)]
}

async function collectDesktopFiles(dir: string, out: Map<string, string>): Promise<void> {
  let entries
  try {
    entries = await readdir(dir, { withFileTypes: true })
  } catch {
    return
  }
  for (const entry of entries) {
    const path = join(dir, entry.name)
    if (entry.isDirectory()) {
      await collectDesktopFiles(path, out)
    } else if (entry.name.endsWith('.desktop') && !out.has(entry.name)) {
      out.set(entry.name, path)
    }
  }
}

/** Parse the `[Desktop Entry]` section of a `.desktop` file. */
export function parseDesktopFile(content: string, file: string): DesktopEntry | undefined {
  const fields = new Map<string, string>()
  let inEntry = false
  for (const rawLine of content.split('\n')) {
    const line = rawLine.trim()
    if (line.startsWith('[') && line.endsWith(']')) {
      inEntry = line === '[Desktop Entry]'
      continue
    }
    if (!inEntry || line === '' || line.startsWith('#')) continue
    const eq = line.indexOf('=')
    if (eq <= 0) continue
    const key = line.slice(0, eq).trim()
    if (!fields.has(key)) fields.set(key, line.slice(eq + 1))
  }
  if (fields.get('Type') !== 'Application') return undefined
  if (fields.get('NoDisplay') === 'true' || fields.get('Hidden') === 'true') {
    return undefined
  }
  const name = fields.get('Name')
  const exec = fields.get('Exec')
  if (!name || !exec) return undefined
  const wmClass = fields.get('StartupWMClass')
  return {
    id: basename(file).replace(/\.desktop$/, ''),
    name,
    exec,
    ...(wmClass ? { startupWmClass: wmClass } : {}),
    file,
  }
}

export async function scanDesktopEntries(
  dirs: ReadonlyArray<string>,
): Promise<Array<DesktopEntry>> {
  const files = new Map<string, string>()
  for (const dir of dirs) await collectDesktopFiles(dir, files)
  const out: Array<DesktopEntry> = []
  for (const file of files.values()) {
    let content: string
    try {
      content = await readFile(file, 'utf8')
    } catch {
      continue
    }
    const entry = parseDesktopFile(content, file)
    if (entry) out.push(entry)
  }
  out.sort((a, b) => a.id.localeCompare(b.id))
  return out
}

const FIELD_CODES = new Set(['f', 'F', 'u', 'U', 'i', 'c', 'k', 'd', 'D', 'n', 'N', 'v', 'm'])

/**
 * Tokenize a freedesktop `Exec` line into argv. Double quotes group
 * tokens, backslash escapes the next character, and field-code
 * tokens (%f %u %i %c %k ...) are dropped since no file or URL is
 * being passed. `%%` inside a token becomes a literal `%`.
 */
export function parseExecLine(exec: string): Array<string> {
  const tokens: Array<string> = []
  let current = ''
  let inQuote = false
  let hasToken = false
  const push = () => {
    if (!hasToken) return
    tokens.push(current)
    current = ''
    hasToken = false
  }
  for (let i = 0; i < exec.length; i++) {
    const ch = exec[i]!
    if (inQuote) {
      if (ch === '"') inQuote = false
      else if (ch === '\\' && i + 1 < exec.length) current += exec[++i]
      else current += ch
      hasToken = true
      continue
    }
    if (ch === '"') {
      inQuote = true
      hasToken = true
    } else if (ch === '\\' && i + 1 < exec.length) {
      current += exec[++i]
      hasToken = true
    } else if (ch === ' ' || ch === '\t') {
      push()
    } else {
      current += ch
      hasToken = true
    }
  }
  push()
  return tokens
    .map((token) => {
      if (token.length === 2 && token[0] === '%' && FIELD_CODES.has(token[1]!)) {
        return undefined
      }
      if (token.includes('%')) {
        return token.replace(/%(.)/g, (_, c: string) =>
          c === '%' ? '%' : FIELD_CODES.has(c) ? '' : `%${c}`,
        )
      }
      return token
    })
    .filter((token): token is string => token !== undefined && token !== '')
}

function windowMatchesEntry(win: Window, entry: DesktopEntry): boolean {
  const app = win.app.toLowerCase()
  if (app === '') return false
  const candidates = [
    entry.id,
    entry.startupWmClass ?? '',
    entry.name,
    basename(parseExecLine(entry.exec)[0] ?? ''),
  ]
  return candidates.some((candidate) => candidate !== '' && candidate.toLowerCase() === app)
}

function resolveEntry(entries: ReadonlyArray<DesktopEntry>, app: string): DesktopEntry | undefined {
  const exact = entries.find((e) => e.id === app)
  if (exact) return exact
  const lower = app.toLowerCase()
  return (
    entries.find((e) => e.id.toLowerCase() === lower) ??
    entries.find((e) => e.name.toLowerCase() === lower)
  )
}

export async function listApps(
  deps: Deps & { desktopAppDirs?: ReadonlyArray<string> },
): Promise<Array<App>> {
  const dirs = deps.desktopAppDirs ?? desktopAppDirs(deps.env)
  const [entries, windowEntries] = await Promise.all([
    scanDesktopEntries(dirs),
    listWindowEntries(deps).catch(() => []),
  ])
  const windows = windowEntries.map((e) => e.window)
  const used = new Set<number>()
  const apps: Array<App> = entries.map((entry) => {
    const owned = windows.filter((w) => {
      if (used.has(w.id)) return false
      const match = windowMatchesEntry(w, entry)
      if (match) used.add(w.id)
      return match
    })
    return { id: entry.id, name: entry.name, windows: owned }
  })
  for (const win of windows) {
    if (used.has(win.id)) continue
    used.add(win.id)
    const appId = win.app || 'unknown'
    const synthetic = apps.find((a) => a.id === appId && a.name === appId)
    if (synthetic) {
      synthetic.windows.push(win)
    } else {
      apps.push({ id: appId, name: appId, windows: [win] })
    }
  }
  return apps
}

export async function launchApp(
  deps: Deps & { desktopAppDirs?: ReadonlyArray<string>; spawn: SpawnFn },
  input: { app: string },
): Promise<void> {
  if (typeof input.app !== 'string' || input.app.trim() === '') {
    throw new Error('app must be a non-empty string')
  }
  const dirs = deps.desktopAppDirs ?? desktopAppDirs(deps.env)
  const entries = await scanDesktopEntries(dirs)
  const entry = resolveEntry(entries, input.app)
  if (!entry) {
    throw new Error(`no desktop application matching "${input.app}"`)
  }
  const argv = parseExecLine(entry.exec)
  if (argv.length === 0) {
    throw new Error(`desktop entry "${entry.id}" has an empty Exec`)
  }
  const { wayland, x11 } = await queryDisplays(deps)
  const env: NodeJS.ProcessEnv = {
    ...process.env,
    WAYLAND_DISPLAY: wayland,
    ...(x11 !== null ? { DISPLAY: x11 } : {}),
  }
  const child = deps.spawn(argv[0]!, argv.slice(1), {
    env,
    detached: true,
    stdio: 'ignore',
  })
  await new Promise<void>((resolve, reject) => {
    child.once('error', (err: unknown) =>
      reject(new Error(`failed to launch "${input.app}": ${(err as Error).message}`)),
    )
    child.once('spawn', () => resolve())
  })
  child.unref()
}
