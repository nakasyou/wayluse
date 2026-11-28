import { mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { afterEach, describe, expect, it } from 'vite-plus/test'
import { optionsFromConfigFile } from '../src/options.ts'
import { createClient } from '../src/backend/client.ts'
import { fakeTransport } from './helpers.ts'

const dirs: Array<string> = []
afterEach(() => {
  for (const dir of dirs.splice(0)) rmSync(dir, { recursive: true, force: true })
})

function configFile(contents: string): string {
  const dir = mkdtempSync(join(tmpdir(), 'sky-cfg-'))
  dirs.push(dir)
  const path = join(dir, 'config.json')
  writeFileSync(path, contents)
  return path
}

describe('optionsFromConfigFile', () => {
  it('returns empty options when OAI_SKY_CONFIG_PATH is unset', () => {
    expect(optionsFromConfigFile({})).toEqual({})
  })

  it('parses documented option fields', () => {
    const path = configFile(
      JSON.stringify({
        target: 'wayluse',
        post_action_sleep_ms: 42,
        mouse_size_px: 24,
        socketPath: '/run/wayluse.ctl',
        enableAudio: true,
      }),
    )
    expect(optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: path })).toEqual({
      post_action_sleep_ms: 42,
      mouse_size_px: 24,
      socketPath: '/run/wayluse.ctl',
      enableAudio: true,
    })
  })

  it('accepts the explicit linux target', () => {
    const path = configFile(JSON.stringify({ target: 'linux' }))
    // linux is valid but carries no extra payload in the file form.
    expect(optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: path })).toEqual({})
  })

  it('fails clearly on invalid JSON', () => {
    const path = configFile('{oops')
    expect(() => optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: path })).toThrow(
      'invalid JSON in OAI_SKY_CONFIG_PATH',
    )
  })

  it('fails clearly on unsupported targets', () => {
    const path = configFile(JSON.stringify({ target: 'macos' }))
    expect(() => optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: path })).toThrow(
      'unsupported target "macos"',
    )
  })

  it('fails clearly on non-object payloads and bad field types', () => {
    const list = configFile('[1,2]')
    expect(() => optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: list })).toThrow(
      'must contain a JSON object',
    )
    const bad = configFile(JSON.stringify({ post_action_sleep_ms: 'x' }))
    expect(() => optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: bad })).toThrow(
      'post_action_sleep_ms must be a finite number',
    )
  })

  it('fails clearly on missing files', () => {
    expect(() => optionsFromConfigFile({ OAI_SKY_CONFIG_PATH: '/no/such/cfg.json' })).toThrow(
      'cannot read OAI_SKY_CONFIG_PATH',
    )
  })
})

describe('createClient options validation', () => {
  it('rejects unsupported targets', () => {
    expect(() => createClient({ target: 'macos' as never })).toThrow('unsupported target "macos"')
  })

  it('rejects out-of-range pointerId', () => {
    expect(() => createClient({ pointerId: 8 })).toThrow('pointerId must be between 0 and 7')
    expect(() => createClient({ pointerId: -1 })).toThrow('pointerId must be between 0 and 7')
  })

  it('defaults to wayluse and retains explicit linux', () => {
    const wayluse = createClient({ transport: fakeTransport() })
    expect(wayluse.target).toBe('wayluse')
    expect(typeof wayluse.list_windows).toBe('function')
    const linux = createClient({ target: 'linux', transport: fakeTransport() })
    expect(linux.target).toBe('linux')
    expect(typeof linux.list_windows).toBe('function')
  })
})
