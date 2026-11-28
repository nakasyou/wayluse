import { resolve } from 'node:path'
import { pathToFileURL } from 'node:url'
import type { FilePickerEntry, QueueFilePickerInput } from '../types/wayluse/FilePicker.ts'
import type { CreatePointerInput, VirtualPointer } from '../types/wayluse/Pointer.ts'
import { run, runLines, runOk, type WayluseTransport } from './protocol.ts'

export function validatePointerId(name: string, id: number): void {
  if (typeof id !== 'number' || !Number.isInteger(id) || id < 0 || id > 7) {
    throw new Error(`${name} must be an integer between 0 and 7`)
  }
}

export function parsePointerListLine(line: string): VirtualPointer | null {
  const m = /^id=(\d+) label=(.*)$/.exec(line)
  if (!m) return null
  return {
    id: Number.parseInt(m[1]!, 10),
    label: m[2]!,
  }
}

export async function listPointers(transport: WayluseTransport): Promise<Array<VirtualPointer>> {
  const lines = await runLines(transport, 'pointer list')
  const out: Array<VirtualPointer> = []
  for (const line of lines) {
    const parsed = parsePointerListLine(line)
    if (parsed) out.push(parsed)
  }
  return out
}

export async function createPointer(
  transport: WayluseTransport,
  input: CreatePointerInput = {},
): Promise<VirtualPointer> {
  if (typeof input !== 'object' || input === null) {
    throw new Error('input must be an object')
  }
  const parts = ['pointer', 'create']
  if (input.id !== undefined) {
    validatePointerId('id', input.id)
    parts.push('--id', String(input.id))
  }
  const label = input.label ?? ''
  if (input.label !== undefined) {
    if (typeof input.label !== 'string') {
      throw new Error('label must be a string')
    }
    if (/[\r\n]/.test(input.label)) {
      throw new Error('label must not contain newlines')
    }
    if (input.label !== '') {
      parts.push('--label', input.label)
    }
  }
  const reply = (await run(transport, parts.join(' '))).trim()
  const m = /^id (\d+)$/.exec(reply)
  if (!m) {
    throw new Error(`unexpected wayluse reply to pointer create: ${reply}`)
  }
  return {
    id: Number.parseInt(m[1]!, 10),
    label,
  }
}

export async function hidePointer(transport: WayluseTransport, pointerId: number): Promise<void> {
  validatePointerId('pointer_id', pointerId)
  await runOk(transport, `pointer hide ${pointerId}`)
}

export async function deletePointer(transport: WayluseTransport, pointerId: number): Promise<void> {
  validatePointerId('pointer_id', pointerId)
  await runOk(transport, `pointer delete ${pointerId}`)
}

function toPickerUriToken(raw: string): string {
  if (typeof raw !== 'string' || raw.trim() === '') {
    throw new Error('picker path must be a non-empty string')
  }
  if (/[\r\n]/.test(raw)) {
    throw new Error('picker path must not contain newlines')
  }
  if (raw.startsWith('file://')) {
    if (/[ \t]/.test(raw)) {
      throw new Error('file:// URI must percent-encode whitespace')
    }
    return raw
  }
  return pathToFileURL(resolve(raw)).href
}

export async function queueFilePicker(
  transport: WayluseTransport,
  input: QueueFilePickerInput,
): Promise<void> {
  if (!input || typeof input !== 'object') {
    throw new Error('input with paths or cancel: true is required')
  }
  if (input.cancel === true) {
    await runOk(transport, 'picker next --cancel')
    return
  }
  if (!('paths' in input) || !Array.isArray(input.paths) || input.paths.length === 0) {
    throw new Error('paths must be a non-empty array of file paths')
  }
  if (input.paths.length > 64) {
    throw new Error('picker next supports at most 64 paths per entry')
  }
  const tokens = input.paths.map(toPickerUriToken)
  await runOk(transport, `picker next ${tokens.join(' ')}`)
}

export function parsePickerListLine(line: string): FilePickerEntry | null {
  const m = /^(\d+) (.+)$/.exec(line)
  if (!m) return null
  const index = Number.parseInt(m[1]!, 10)
  const rest = m[2]!.trim()
  if (rest === 'cancel') {
    return { index, cancel: true, uris: [] }
  }
  return {
    index,
    cancel: false,
    uris: rest.split(/\s+/).filter(Boolean),
  }
}

export async function listFilePickerQueue(
  transport: WayluseTransport,
): Promise<Array<FilePickerEntry>> {
  const lines = await runLines(transport, 'picker list')
  const out: Array<FilePickerEntry> = []
  for (const line of lines) {
    const parsed = parsePickerListLine(line)
    if (parsed) out.push(parsed)
  }
  return out
}

export async function clearFilePickerQueue(transport: WayluseTransport): Promise<void> {
  await runOk(transport, 'picker clear')
}
