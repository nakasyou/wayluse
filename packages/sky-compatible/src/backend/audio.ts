import { readFile } from 'node:fs/promises'
import { join } from 'node:path'
import type { Audio } from '../types/full-desktop/Audio.ts'
import type { CommandRunner, SpawnedChild, SpawnFn } from './sys.ts'
import { isNotFound } from './sys.ts'

export const MIN_AUDIO_MS = 100
export const MAX_AUDIO_MS = 300_000
export const DEFAULT_AUDIO_MS = 60_000

export type ActiveRecording = {
  proc: SpawnedChild
  filepath: string
}

export function validateMaxDuration(ms: number | undefined): number {
  const value = ms ?? DEFAULT_AUDIO_MS
  if (!Number.isFinite(value) || value < MIN_AUDIO_MS || value > MAX_AUDIO_MS) {
    throw new Error(`max_duration_ms must be between ${MIN_AUDIO_MS} and ${MAX_AUDIO_MS}`)
  }
  return value
}

/**
 * Start recording the default output's monitor source to a 24 kHz
 * stereo WAV via `pactl` + `ffmpeg`.
 */
export async function startRecording(
  deps: { runner: CommandRunner; spawn: SpawnFn; tmpDir: string },
  maxDurationMs: number | undefined,
): Promise<ActiveRecording> {
  const ms = validateMaxDuration(maxDurationMs)
  let sink: string
  try {
    const res = await deps.runner('pactl', ['get-default-sink'])
    sink = Buffer.from(res.stdout).toString('utf8').trim()
    if (res.code !== 0 || sink === '') {
      throw new Error(
        `pactl get-default-sink failed: ${Buffer.from(res.stderr).toString('utf8').trim()}`,
      )
    }
  } catch (err) {
    if (isNotFound(err)) {
      throw new Error('pactl is required for audio recording (install libpulse/pipewire-pulse)')
    }
    throw err
  }
  const filepath = join(deps.tmpDir, `sky-audio-${Date.now()}.wav`)
  const args = [
    '-y',
    '-loglevel',
    'error',
    '-f',
    'pulse',
    '-i',
    `${sink}.monitor`,
    '-ac',
    '2',
    '-ar',
    '24000',
    '-t',
    (ms / 1000).toFixed(3),
    filepath,
  ]
  let proc: SpawnedChild
  try {
    proc = deps.spawn('ffmpeg', args, { stdio: 'ignore' })
  } catch (err) {
    if (isNotFound(err)) {
      throw new Error('ffmpeg is required for audio recording')
    }
    throw err
  }
  return { proc, filepath }
}

/**
 * Stop an active recording (SIGINT lets ffmpeg finalize the WAV
 * header; SIGKILL after a grace period), then read the file.
 */
export async function stopRecording(active: ActiveRecording): Promise<Audio> {
  active.proc.kill('SIGINT')
  const exited = await new Promise<boolean>((resolve) => {
    const timer = setTimeout(() => resolve(false), 10_000)
    active.proc.once('exit', () => {
      clearTimeout(timer)
      resolve(true)
    })
    active.proc.once('close', () => {
      clearTimeout(timer)
      resolve(true)
    })
    active.proc.once('error', () => {
      clearTimeout(timer)
      resolve(true)
    })
  })
  if (!exited) active.proc.kill('SIGKILL')
  const bytes = new Uint8Array(await readFile(active.filepath))
  return {
    filepath: active.filepath,
    bytes,
    data_url: `data:audio/wav;base64,${Buffer.from(bytes).toString('base64')}`,
  }
}
