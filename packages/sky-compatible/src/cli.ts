#!/usr/bin/env node
import { JsonRpcError, WayluseClient } from './backend/protocol.ts'
import { AxError, type AxErrorCode } from './ax/index.ts'

export interface ParsedCliFlags {
  positionals: string[]
  target?: string
  interactive: boolean
  compact: boolean
  skeleton?: boolean | number
  root?: string
  query?: string
  diff: boolean
  json: boolean
  right: boolean
  double: boolean
  deep: boolean
  synthetic: boolean
  mod?: string
  pages?: number
  px?: number
  prompt?: string
  claim?: number
  format?: 'text' | 'html' | 'md'
  method?: string
  status?: number
  limit?: number
  offset?: number
  levels?: string[]
  clear: boolean
  captureNetwork: boolean
}

export function parseCliArgs(argv: string[]): ParsedCliFlags {
  const flags: ParsedCliFlags = {
    positionals: [],
    interactive: false,
    compact: true,
    diff: false,
    json: false,
    right: false,
    double: false,
    deep: false,
    synthetic: false,
    clear: false,
    captureNetwork: false,
  }
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i]!
    switch (a) {
      case '-t':
      case '--target':
        flags.target = argv[++i]
        break
      case '-i':
      case '--interactive':
        flags.interactive = true
        break
      case '-c':
      case '--compact':
        flags.compact = true
        break
      case '--no-compact':
        flags.compact = false
        break
      case '--skeleton': {
        const next = argv[i + 1]
        if (next && /^\d+$/.test(next)) {
          flags.skeleton = Number(next)
          i += 1
        } else {
          flags.skeleton = true
        }
        break
      }
      case '--root':
        flags.root = argv[++i]
        break
      case '-q':
      case '--query':
        flags.query = argv[++i]
        break
      case '--diff':
        flags.diff = true
        break
      case '--json':
        flags.json = true
        break
      case '--right':
        flags.right = true
        break
      case '--double':
        flags.double = true
        break
      case '--deep':
        flags.deep = true
        break
      case '--synthetic':
        flags.synthetic = true
        break
      case '--mod':
        flags.mod = argv[++i]
        break
      case '--pages':
        flags.pages = Number(argv[++i])
        break
      case '--px':
        flags.px = Number(argv[++i])
        break
      case '--prompt':
        flags.prompt = argv[++i]
        break
      case '--claim':
        flags.claim = Number(argv[++i])
        break
      case '--format':
        flags.format = argv[++i] as 'text' | 'html' | 'md'
        break
      case '--method':
        flags.method = argv[++i]
        break
      case '--status':
        flags.status = Number(argv[++i])
        break
      case '--limit':
        flags.limit = Number(argv[++i])
        break
      case '--offset':
        flags.offset = Number(argv[++i])
        break
      case '--level':
      case '--levels': {
        const val = argv[++i] ?? ''
        const parts = val
          .split(',')
          .map((s) => s.trim())
          .filter(Boolean)
        flags.levels = [...(flags.levels ?? []), ...parts]
        break
      }
      case '--clear':
        flags.clear = true
        break
      case '--capture-network':
        flags.captureNetwork = true
        break
      default:
        flags.positionals.push(a)
    }
  }
  return flags
}

function splitBatchLine(line: string): string[] {
  const out: string[] = []
  let cur = ''
  let quote: '"' | "'" | null = null
  for (let i = 0; i < line.length; i += 1) {
    const ch = line[i]!
    if (quote) {
      if (ch === quote) quote = null
      else cur += ch
    } else if (ch === '"' || ch === "'") {
      quote = ch
    } else if (/\s/.test(ch)) {
      if (cur.length > 0) {
        out.push(cur)
        cur = ''
      }
    } else {
      cur += ch
    }
  }
  if (cur.length > 0) out.push(cur)
  return out
}

function buildRpcStep(
  cmd: string,
  rawArgs: string[],
): { method: string; params: Record<string, unknown>; flags: ParsedCliFlags } {
  const flags = parseCliArgs(rawArgs)
  const [arg1, arg2, ...rest] = flags.positionals
  const withSurface = (base: Record<string, unknown>, inferred?: string) => {
    const surface = flags.target ?? inferred
    if (
      surface &&
      !surface.startsWith('@') &&
      !surface.includes(',') &&
      !surface.startsWith('role:')
    ) {
      base.surface = surface
    } else if (flags.target) {
      base.surface = flags.target
    }
    return base
  }

  switch (cmd) {
    case 'surfaces':
      return { method: 'ax/surfaces', params: {}, flags }
    case 'open':
      if (!arg1)
        throw new AxError(
          'INVALID_ARGS',
          'usage: wayluse-ax open <url> [--claim <tabId>] [-i] [--capture-network]',
        )
      return {
        method: 'ax/open',
        params: {
          url: arg1,
          interactive: flags.interactive,
          compact: flags.compact,
          ...(flags.claim !== undefined ? { claimTabId: flags.claim } : {}),
          ...(flags.captureNetwork ? { captureNetwork: true } : {}),
        },
        flags,
      }
    case 'snap':
    case 'snapshot':
      return {
        method: 'ax/snapshot',
        params: withSurface(
          {
            interactive: flags.interactive,
            compact: flags.compact,
            ...(flags.skeleton !== undefined ? { skeleton: flags.skeleton } : {}),
            ...(flags.root ? { root: flags.root } : {}),
            ...(flags.query ? { query: flags.query } : {}),
            diff: flags.diff,
            ...(flags.deep ? { deep: true } : {}),
          },
          flags.root,
        ),
        flags,
      }
    case 'click':
      if (!arg1)
        throw new AxError(
          'INVALID_ARGS',
          'usage: wayluse-ax click <@ref|x,y|role:...> [-t <surface>]',
        )
      return {
        method: 'ax/click',
        params: withSurface(
          {
            target: arg1,
            button: flags.right ? 'right' : 'left',
            count: flags.double ? 2 : 1,
            ...(flags.synthetic ? { synthetic: true } : {}),
            ...(flags.mod ? { key: flags.mod } : {}),
          },
          arg1,
        ),
        flags,
      }
    case 'fill':
      if (!arg1 || arg2 === undefined)
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax fill <@ref> <text>')
      return {
        method: 'ax/fill',
        params: withSurface({ target: arg1, value: arg2 }, arg1),
        flags,
      }
    case 'type':
    case 'paste':
      if (!arg1 || arg2 === undefined)
        throw new AxError('INVALID_ARGS', `usage: wayluse-ax ${cmd} <@ref|-> <text>`)
      return {
        method: cmd === 'paste' ? 'ax/paste' : 'ax/type',
        params: withSurface(
          {
            ...(arg1 === '-' ? {} : { target: arg1 }),
            text: arg2,
            ...(flags.format ? { format: flags.format } : {}),
          },
          arg1 === '-' ? undefined : arg1,
        ),
        flags,
      }
    case 'key':
    case 'press':
      if (!arg1 || !arg2)
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax key <@ref|-> <chord>')
      return {
        method: 'ax/press',
        params: withSurface(
          {
            ...(arg1 === '-' ? {} : { target: arg1 }),
            key: arg2,
          },
          arg1 === '-' ? undefined : arg1,
        ),
        flags,
      }
    case 'select':
      if (!arg1 || !arg2)
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax select <@ref> <value...>')
      return {
        method: 'ax/select',
        params: withSurface({ target: arg1, value: [arg2, ...rest] }, arg1),
        flags,
      }
    case 'scroll':
      if (!arg1 || !arg2)
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax scroll <@ref|-> <up|down|left|right>')
      return {
        method: 'ax/scroll',
        params: withSurface(
          {
            ...(arg1 === '-' ? {} : { target: arg1 }),
            direction: arg2,
            ...(flags.pages !== undefined ? { pages: flags.pages } : {}),
            ...(flags.px !== undefined ? { px: flags.px } : {}),
          },
          arg1 === '-' ? undefined : arg1,
        ),
        flags,
      }
    case 'drag':
      if (!arg1 || !arg2) throw new AxError('INVALID_ARGS', 'usage: wayluse-ax drag <from> <to>')
      return {
        method: 'ax/drag',
        params: withSurface({ from: arg1, to: arg2 }, arg1),
        flags,
      }
    case 'action':
      if (!arg1 || !arg2)
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax action <@ref> <actionName>')
      return {
        method: 'ax/action',
        params: withSurface({ target: arg1, action: arg2 }, arg1),
        flags,
      }
    case 'dialog':
      if (arg1 !== 'accept' && arg1 !== 'dismiss') {
        throw new AxError(
          'INVALID_ARGS',
          'usage: wayluse-ax dialog <accept|dismiss> [--prompt <text>] -t <tab:...>',
        )
      }
      return {
        method: 'ax/dialog',
        params: withSurface({
          action: arg1,
          ...(flags.prompt !== undefined ? { promptText: flags.prompt } : {}),
        }),
        flags,
      }
    case 'network': {
      const sub = arg1 ?? 'requests'
      if (!['start', 'stop', 'requests', 'search', 'list', 'get', 'detail'].includes(sub)) {
        throw new AxError(
          'INVALID_ARGS',
          'usage: wayluse-ax network <start|stop|requests|search|list|get> [id] [-t <surface>]',
        )
      }
      if ((sub === 'get' || sub === 'detail') && !arg2) {
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax network get <id> [-t <surface>]')
      }
      return {
        method: 'ax/network',
        params: withSurface({
          action: sub,
          ...(arg2 ? { id: arg2 } : {}),
          ...(flags.query !== undefined ? { query: flags.query } : {}),
          ...(flags.method !== undefined ? { method: flags.method } : {}),
          ...(flags.status !== undefined ? { status: flags.status } : {}),
          ...(flags.limit !== undefined ? { limit: flags.limit } : {}),
          ...(flags.offset !== undefined ? { offset: flags.offset } : {}),
        }),
        flags,
      }
    }
    case 'console': {
      const sub = arg1 ?? 'logs'
      if (sub !== 'logs' && sub !== 'clear') {
        throw new AxError(
          'INVALID_ARGS',
          'usage: wayluse-ax console [logs|clear] [-t <surface>] [-q <filter>] [--level <l1,l2>] [--limit <N>] [--clear]',
        )
      }
      return {
        method: 'ax/console',
        params: withSurface({
          action: sub,
          ...(flags.query !== undefined ? { filter: flags.query } : {}),
          ...(flags.levels && flags.levels.length > 0 ? { levels: flags.levels } : {}),
          ...(flags.limit !== undefined ? { limit: flags.limit } : {}),
          ...(flags.clear || sub === 'clear' ? { clear: true } : {}),
        }),
        flags,
      }
    }
    case 'picker':
      if (arg1 !== 'next' || !arg2) {
        throw new AxError('INVALID_ARGS', 'usage: wayluse-ax picker next <path...>')
      }
      return {
        method: 'ax/picker_next',
        params: { paths: [arg2, ...rest] },
        flags,
      }
    default:
      throw new AxError(
        'INVALID_ARGS',
        `Unknown command ${JSON.stringify(cmd)}. Available: surfaces, open, snap, click, fill, type, paste, key, select, scroll, drag, action, dialog, network, console, picker, batch`,
      )
  }
}

async function runCommand(client: WayluseClient, cmd: string, rawArgs: string[]): Promise<void> {
  if (cmd === 'batch') {
    const steps = rawArgs.map((item) => {
      const [subCmd, ...subArgs] = splitBatchLine(item)
      const built = buildRpcStep(subCmd ?? '', subArgs)
      return { method: built.method, params: built.params }
    })
    const res = await client.request('ax/batch', { steps })
    console.log(JSON.stringify(res, null, 2))
    return
  }

  const { method, params, flags } = buildRpcStep(cmd, rawArgs)
  const res = await client.request<Record<string, unknown>>(method, params)

  if (cmd === 'surfaces' && !flags.json && Array.isArray(res.surfaces)) {
    const list = res.surfaces as Array<{
      id: string
      kind: string
      backend: string
      app?: string
      url?: string
      title?: string
    }>
    if (list.length === 0) {
      console.log('(no active surfaces)')
    } else {
      for (const s of list) {
        console.log(
          `${s.id}\t${s.kind}\t${s.backend}\t${s.app ?? s.url ?? ''}\t${JSON.stringify(s.title ?? '')}`,
        )
      }
    }
    return
  }

  if (!flags.json && typeof res.text === 'string') {
    console.log(res.text)
    return
  }
  console.log(JSON.stringify(res, null, 2))
}

async function main(): Promise<void> {
  const [cmd, ...rest] = process.argv.slice(2)
  if (!cmd || cmd === '--help' || cmd === '-h') {
    console.log(`wayluse-ax — Unified Accessibility & Browser Automation CLI (via wayluse connect)

Usage:
  wayluse-ax surfaces [--json]
  wayluse-ax open <url> [--claim <tabId>] [-i] [--capture-network] [--json]
  wayluse-ax snap [-t <win:...|tab:...>] [-i] [-c] [--deep] [--skeleton [depth]] [--root <@ref>] [-q <query>] [--diff] [--json]
  wayluse-ax click <@ref|x,y|role:button[name="..."]> [-t <surface>] [--right] [--double] [--synthetic]
  wayluse-ax fill <@ref> <text> [-t <surface>]
  wayluse-ax type <@ref|-> <text> [-t <surface>]
  wayluse-ax paste <@ref|-> <text> [-t <surface>]
  wayluse-ax key <@ref|-> <chord> [-t <surface>]
  wayluse-ax select <@ref> <value...> [-t <surface>]
  wayluse-ax scroll <@ref|-> <up|down|left|right> [--pages N | --px N] [-t <surface>]
  wayluse-ax drag <from> <to> [-t <surface>]
  wayluse-ax action <@ref> <actionName> [-t <surface>]
  wayluse-ax dialog <accept|dismiss> [--prompt <text>] -t <tab:...>
  wayluse-ax network <start|stop|requests|search|list|get> [id] [-t <surface>] [-q <query>] [--method <M>] [--status <N>] [--limit <N>] [--offset <N>] [--json]
  wayluse-ax console [logs|clear] [-t <surface>] [-q <filter>] [--level <l1,l2>] [--limit <N>] [--clear] [--json]
  wayluse-ax picker next <path...>
  wayluse-ax batch '<cmd1>' '<cmd2>' ...`)
    return
  }

  const client = new WayluseClient()
  try {
    await runCommand(client, cmd, rest)
  } catch (err) {
    if (err instanceof JsonRpcError && typeof err.data === 'object' && err.data !== null) {
      console.error(JSON.stringify({ ok: false, error: err.data }))
      process.exitCode = 1
    } else if (err instanceof AxError) {
      console.error(
        JSON.stringify({
          ok: false,
          error: {
            code: err.code as AxErrorCode,
            message: err.message,
            retryable: err.retryable,
            action_may_have_fired: err.action_may_have_fired,
          },
        }),
      )
      process.exitCode = 1
    } else {
      console.error(
        JSON.stringify({
          ok: false,
          error: {
            code: 'INTERNAL_ERROR',
            message: err instanceof Error ? err.message : String(err),
          },
        }),
      )
      process.exitCode = 1
    }
  } finally {
    client.close()
  }
}

const isEntrypoint =
  typeof process !== 'undefined' &&
  Array.isArray(process.argv) &&
  process.argv[1] !== undefined &&
  (process.argv[1].endsWith('cli.ts') ||
    process.argv[1].endsWith('cli.mjs') ||
    process.argv[1].endsWith('wayluse-ax'))

if (isEntrypoint) {
  await main()
}
