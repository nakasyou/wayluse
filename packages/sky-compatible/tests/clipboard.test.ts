import { describe, expect, it } from 'vite-plus/test'
import { ClipboardStore, UNKNOWN_HANDLE_ERROR, wlCopy, wlPaste } from '../src/backend/clipboard.ts'
import { fakeRunner } from './helpers.ts'

describe('ClipboardStore', () => {
  it('saves and reads back immutable snapshots', () => {
    const store = new ClipboardStore()
    const handle = store.save(new Uint8Array([1, 2, 3]))
    expect(handle).toMatch(/^clip-/)
    expect(store.get(handle)).toEqual(new Uint8Array([1, 2, 3]))
  })

  it('handles are reusable across reads', () => {
    const store = new ClipboardStore()
    const handle = store.save(new Uint8Array([9]))
    store.get(handle)
    expect(store.get(handle)).toEqual(new Uint8Array([9]))
  })

  it('throws the exact error for unknown handles', () => {
    const store = new ClipboardStore()
    expect(() => store.get('clip-nope')).toThrow(UNKNOWN_HANDLE_ERROR)
    expect(() => store.get('clip-nope')).toThrow(
      'unknown clipboard handle; copy again in this Linux helper',
    )
  })

  it('release is idempotent', () => {
    const store = new ClipboardStore()
    const handle = store.save(new Uint8Array([1]))
    store.release(handle)
    store.release(handle)
    store.release('never-existed')
    expect(() => store.get(handle)).toThrow(UNKNOWN_HANDLE_ERROR)
  })
})

describe('wl-paste / wl-copy wrappers', () => {
  it('wl-paste returns stdout bytes', async () => {
    const runner = fakeRunner(() => ({
      stdout: new TextEncoder().encode('hello'),
    }))
    await expect(wlPaste(runner)).resolves.toEqual(new TextEncoder().encode('hello'))
  })

  it('wl-paste returns empty bytes on non-zero exit', async () => {
    const runner = fakeRunner(() => ({ code: 1 }))
    await expect(wlPaste(runner)).resolves.toEqual(new Uint8Array(0))
  })

  it('wl-paste explains missing wl-clipboard', async () => {
    const err = new Error('spawn wl-paste ENOENT') as NodeJS.ErrnoException
    err.code = 'ENOENT'
    const runner = fakeRunner(() => {
      throw err
    })
    await expect(wlPaste(runner)).rejects.toThrow('wl-paste is required for clipboard operations')
  })

  it('wl-copy pipes stdin and reports failures', async () => {
    const inputs: Array<string | Uint8Array | undefined> = []
    const runner = fakeRunner((_cmd, _args, input) => {
      inputs.push(input)
      return {}
    })
    await wlCopy(runner, new Uint8Array([65]))
    expect(inputs[0]).toEqual(new Uint8Array([65]))

    const failing = fakeRunner(() => ({
      code: 2,
      stderr: new TextEncoder().encode('no seat'),
    }))
    await expect(wlCopy(failing, new Uint8Array([65]))).rejects.toThrow('wl-copy exited 2: no seat')
  })
})
