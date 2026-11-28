import { execFile, spawn } from 'node:child_process'
import { access } from 'node:fs/promises'
import { constants } from 'node:fs'

export type RunResult = {
  stdout: Uint8Array
  stderr: Uint8Array
  code: number
}

export type RunOptions = {
  /** Data written to the child's stdin before it is closed. */
  input?: string | Uint8Array
  /** Kill the child after this many milliseconds (default 15000). */
  timeoutMs?: number
  env?: NodeJS.ProcessEnv
}

/**
 * Runs a short-lived helper command to completion. Never invokes a
 * shell. Resolves with captured output; rejects only on spawn-level
 * failures such as ENOENT.
 */
export type CommandRunner = (
  cmd: string,
  args: ReadonlyArray<string>,
  options?: RunOptions,
) => Promise<RunResult>

export const defaultRunner: CommandRunner = (cmd, args, options = {}) =>
  new Promise<RunResult>((resolve, reject) => {
    const child = execFile(
      cmd,
      [...args],
      {
        encoding: 'buffer',
        timeout: options.timeoutMs ?? 15_000,
        maxBuffer: 64 * 1024 * 1024,
        env: options.env ?? process.env,
      },
      (error, stdout, stderr) => {
        if (error && (error as NodeJS.ErrnoException).code === 'ENOENT') {
          reject(error)
          return
        }
        if (error && error.killed) {
          reject(new Error(`${cmd} timed out`))
          return
        }
        const code = typeof child.exitCode === 'number' ? child.exitCode : 1
        resolve({
          stdout: new Uint8Array(stdout as Buffer),
          stderr: new Uint8Array(stderr as Buffer),
          code,
        })
      },
    )
    if (options.input !== undefined && child.stdin) {
      child.stdin.write(options.input)
    }
    if (child.stdin) child.stdin.end()
  })

export function isNotFound(err: unknown): boolean {
  return typeof err === 'object' && err !== null && (err as NodeJS.ErrnoException).code === 'ENOENT'
}

/** Long-lived child process launcher (audio recorder, launch_app). */
export type SpawnOptions = {
  env?: NodeJS.ProcessEnv
  detached?: boolean
  stdio?: 'ignore'
}

export type SpawnedChild = {
  pid?: number
  kill(signal?: NodeJS.Signals | number): boolean
  unref(): void
  once(
    event: 'spawn' | 'error' | 'exit' | 'close',
    listener: (...args: Array<any>) => void,
  ): unknown
}

export type SpawnFn = (
  cmd: string,
  args: ReadonlyArray<string>,
  options: SpawnOptions,
) => SpawnedChild

export const defaultSpawn: SpawnFn = (cmd, args, options) =>
  spawn(cmd, [...args], {
    env: options.env ?? process.env,
    detached: options.detached ?? false,
    stdio: options.stdio ?? 'ignore',
    shell: false,
  }) as unknown as SpawnedChild

/** True when `cmd` resolves on PATH and is executable. */
export async function commandExists(cmd: string): Promise<boolean> {
  if (cmd.includes('/')) {
    try {
      await access(cmd, constants.X_OK)
      return true
    } catch {
      return false
    }
  }
  const pathEnv = process.env.PATH ?? ''
  for (const dir of pathEnv.split(':')) {
    if (!dir) continue
    try {
      await access(`${dir}/${cmd}`, constants.X_OK)
      return true
    } catch {
      /* keep looking */
    }
  }
  return false
}
