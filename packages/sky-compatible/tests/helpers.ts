import { writeFileSync } from 'node:fs'
import { ActionSettler } from '../src/backend/action-settler.ts'
import { buildClient, buildWayluseClient, type ClientDeps } from '../src/backend/client.ts'
import type { WayluseTransport } from '../src/backend/protocol.ts'
import type { CommandRunner, RunOptions, RunResult, SpawnedChild } from '../src/backend/sys.ts'
import type { FullDesktopComputerUseClient } from '../src/types/full-desktop/FullDesktopComputerUseClient.ts'
import type { WayluseComputerUseClient } from '../src/types/wayluse/WayluseComputerUseClient.ts'

export type FakeTransport = WayluseTransport & { commands: Array<string> }

export const LIST_REPLY =
  'conn=1 surface=10 pointer=20 keyboard=30 seatv=7 real_ser=11 popups=0 keymap=1 shotbuf=40 app_id="foot" title="term"\n' +
  'end\n'

export const TOPLEVELS_REPLY = 'id=1 app_id="foot" title="term" state=activated\n' + 'end\n'

export function fakeTransport(handler?: (line: string) => string): FakeTransport {
  const commands: Array<string> = []
  const fallback = (line: string): string => {
    const cmd = line.split(' ')[0]
    if (cmd === 'list') return LIST_REPLY
    if (cmd === 'toplevels') return TOPLEVELS_REPLY
    if (cmd === 'display') return 'wayland=wayland-0 x11=none\n'
    if (cmd === 'shot') return 'ok 800x600\n'
    return 'ok\n'
  }
  return {
    commands,
    command(line: string): Promise<string> {
      commands.push(line)
      return Promise.resolve(handler ? handler(line) : fallback(line))
    },
  }
}

export function fakeRunner(
  handler?: (
    cmd: string,
    args: ReadonlyArray<string>,
    input?: string | Uint8Array,
  ) => Partial<RunResult>,
): CommandRunner & { calls: Array<string> } {
  const calls: Array<string> = []
  const runner = (
    cmd: string,
    args: ReadonlyArray<string>,
    options: RunOptions = {},
  ): Promise<RunResult> => {
    calls.push([cmd, ...args].join(' '))
    const out = handler?.(cmd, args, options.input) ?? {}
    return Promise.resolve({
      stdout: out.stdout ?? new Uint8Array(0),
      stderr: out.stderr ?? new Uint8Array(0),
      code: out.code ?? 0,
    })
  }
  return Object.assign(runner, { calls })
}

/** Runner that writes a tiny JPEG when a transcode tool is invoked. */
export function jpegRunner(): CommandRunner & { calls: Array<string> } {
  return fakeRunner((cmd, args) => {
    if (cmd === 'ffmpeg' || cmd === 'magick' || cmd === 'convert') {
      writeFileSync(args[args.length - 1]!, JPEG_BYTES)
    }
    return {}
  })
}

// Minimal JPEG: SOI + APP0 + EOI markers (enough to assert non-empty bytes).
export const JPEG_BYTES = new Uint8Array([
  0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x01, 0x00, 0x00, 0xff, 0xd9,
])

export function fakeSpawn() {
  const spawned: Array<{ cmd: string; args: Array<string>; env?: NodeJS.ProcessEnv }> = []
  const spawn = (
    cmd: string,
    args: ReadonlyArray<string>,
    options: { env?: NodeJS.ProcessEnv },
  ): SpawnedChild => {
    spawned.push({ cmd, args: [...args], env: options.env })
    const listeners = new Map<string, Array<(...a: Array<unknown>) => void>>()
    queueMicrotask(() => {
      for (const fn of listeners.get('spawn') ?? []) fn()
    })
    return {
      pid: 4321,
      kill: () => true,
      unref: () => undefined,
      once(event: string, listener: (...a: Array<unknown>) => void) {
        const list = listeners.get(event) ?? []
        list.push(listener)
        listeners.set(event, list)
        return undefined
      },
    }
  }
  return { spawn, spawned }
}

export function makeClient(overrides: Partial<ClientDeps> = {}): {
  client: FullDesktopComputerUseClient
  transport: FakeTransport
  runner: CommandRunner & { calls: Array<string> }
} {
  const transport = (overrides.transport ?? fakeTransport()) as FakeTransport
  const runner = (overrides.runner ?? jpegRunner()) as CommandRunner & { calls: Array<string> }
  const client = buildClient({
    transport,
    runner,
    spawn: overrides.spawn ?? fakeSpawn().spawn,
    env: overrides.env ?? {},
    settler: overrides.settler ?? new ActionSettler(0),
    tmpDir: overrides.tmpDir ?? '/tmp',
    enableAudio: overrides.enableAudio ?? false,
    ...(overrides.pointerId !== undefined ? { pointerId: overrides.pointerId } : {}),
    ...(overrides.desktopAppDirs !== undefined ? { desktopAppDirs: overrides.desktopAppDirs } : {}),
  })
  return { client, transport, runner }
}

export function makeWayluseClient(overrides: Partial<ClientDeps> = {}): {
  client: WayluseComputerUseClient
  transport: FakeTransport
  runner: CommandRunner & { calls: Array<string> }
} {
  const transport = (overrides.transport ?? fakeTransport()) as FakeTransport
  const runner = (overrides.runner ?? jpegRunner()) as CommandRunner & { calls: Array<string> }
  const client = buildWayluseClient({
    transport,
    runner,
    spawn: overrides.spawn ?? fakeSpawn().spawn,
    env: overrides.env ?? {},
    settler: overrides.settler ?? new ActionSettler(0),
    tmpDir: overrides.tmpDir ?? '/tmp',
    enableAudio: overrides.enableAudio ?? false,
    ...(overrides.pointerId !== undefined ? { pointerId: overrides.pointerId } : {}),
    ...(overrides.desktopAppDirs !== undefined ? { desktopAppDirs: overrides.desktopAppDirs } : {}),
  })
  return { client, transport, runner }
}
