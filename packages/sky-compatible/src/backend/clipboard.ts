import { randomUUID } from 'node:crypto'
import type { CommandRunner } from './sys.ts'
import { isNotFound } from './sys.ts'

export const UNKNOWN_HANDLE_ERROR = 'unknown clipboard handle; copy again in this Linux helper'

/**
 * In-memory store of immutable clipboard snapshots. Handles are
 * reusable across pastes and releasing is idempotent.
 */
export class ClipboardStore {
  private readonly snapshots = new Map<string, Uint8Array>()

  save(data: Uint8Array): string {
    const handle = `clip-${randomUUID()}`
    this.snapshots.set(handle, data)
    return handle
  }

  get(handle: string): Uint8Array {
    const data = this.snapshots.get(handle)
    if (data === undefined) throw new Error(UNKNOWN_HANDLE_ERROR)
    return data
  }

  has(handle: string): boolean {
    return this.snapshots.has(handle)
  }

  /** Idempotent: releasing an unknown or already-released handle is a no-op. */
  release(handle: string): void {
    this.snapshots.delete(handle)
  }
}

const CLIPBOARD_HINT = 'install wl-clipboard'

/** Read the current Wayland clipboard contents via `wl-paste`. */
export async function wlPaste(runner: CommandRunner): Promise<Uint8Array> {
  try {
    const res = await runner('wl-paste', ['--no-newline'])
    if (res.code !== 0) return new Uint8Array(0)
    return res.stdout
  } catch (err) {
    if (isNotFound(err)) {
      throw new Error(`wl-paste is required for clipboard operations (${CLIPBOARD_HINT})`)
    }
    throw err
  }
}

/** Write bytes to the Wayland clipboard via `wl-copy`. */
export async function wlCopy(runner: CommandRunner, data: Uint8Array): Promise<void> {
  try {
    const res = await runner('wl-copy', [], { input: data })
    if (res.code !== 0) {
      throw new Error(
        `wl-copy exited ${res.code}: ${Buffer.from(res.stderr).toString('utf8').trim()}`,
      )
    }
  } catch (err) {
    if (isNotFound(err)) {
      throw new Error(`wl-copy is required for clipboard operations (${CLIPBOARD_HINT})`)
    }
    throw err
  }
}
