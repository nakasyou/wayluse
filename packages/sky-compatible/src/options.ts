import { readFileSync } from 'node:fs'
import type { WayluseTransport } from './backend/protocol.ts'

/**
 * Options accepted by `createClient()`. Defaults to `target: "wayluse"`;
 * pass `target: "linux"` for the explicit `@oai/sky` Linux-compatible
 * `FullDesktopComputerUseClient` view. Every field is optional so
 * `createClient()` works on a stock Wayland session with a running
 * `wayluse` daemon.
 */
export type SkyCompatibleOptions = {
  target?: 'wayluse' | 'linux'
  /**
   * Minimum milliseconds between input actions and subsequent
   * actions/screenshots/audio. Default: 100. Set 0 to disable.
   */
  post_action_sleep_ms?: number
  /**
   * Compatibility option accepted from @oai/sky LinuxOptions.
   * Default: 0.
   */
  mouse_size_px?: number
  /**
   * Path to the wayluse control socket. Defaults to WAYLUSE_SOCK /
   * WAYCTL_SOCK / $XDG_RUNTIME_DIR/<socketName>.ctl.
   */
  socketPath?: string
  /** Wayluse socket name (default: "wayluse"). Ignored if socketPath is set. */
  socketName?: string
  /**
   * Virtual pointer ID (0-7) to pass as `--pointer N` when injecting
   * pointer actions. Optional.
   */
  pointerId?: number
  /**
   * Enable start_audio_recording / stop_audio_recording methods on the
   * client. Defaults to process.env.SKY_ENABLE_AUDIO === "1".
   */
  enableAudio?: boolean
  /**
   * Optional custom directories for .desktop scanning (mainly for
   * testing).
   */
  desktopAppDirs?: Array<string>
  /** Optional temp dir override for screenshots/audio (default: os.tmpdir()). */
  tmpDir?: string
  /** Optional injectable WayluseTransport for testing. */
  transport?: WayluseTransport
  /** Explicit path to the `wayluse` CLI binary used for `wayluse connect`. */
  wayluseBin?: string
}

/**
 * Read `OAI_SKY_CONFIG_PATH` (when set) into client options for the
 * default `sky` singleton. Throws a clear error on unreadable files,
 * invalid JSON, non-object payloads, or a non-linux `target`.
 */
export function optionsFromConfigFile(env: NodeJS.ProcessEnv = process.env): SkyCompatibleOptions {
  const configPath = env.OAI_SKY_CONFIG_PATH
  if (!configPath) return {}
  let raw: string
  try {
    raw = readFileSync(configPath, 'utf8')
  } catch (err) {
    throw new Error(`cannot read OAI_SKY_CONFIG_PATH ${configPath}: ${(err as Error).message}`)
  }
  let parsed: unknown
  try {
    parsed = JSON.parse(raw)
  } catch (err) {
    throw new Error(`invalid JSON in OAI_SKY_CONFIG_PATH ${configPath}: ${(err as Error).message}`)
  }
  if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) {
    throw new Error(`OAI_SKY_CONFIG_PATH ${configPath} must contain a JSON object`)
  }
  const config = parsed as Record<string, unknown>
  if (config.target !== undefined && config.target !== 'linux' && config.target !== 'wayluse') {
    throw new Error(
      `OAI_SKY_CONFIG_PATH ${configPath} requests unsupported target ${JSON.stringify(config.target)} (only "wayluse" and "linux" are available)`,
    )
  }
  const options: SkyCompatibleOptions = {}
  const numericKeys = ['post_action_sleep_ms', 'mouse_size_px', 'pointerId'] as const
  for (const key of numericKeys) {
    const value = config[key]
    if (value !== undefined) {
      if (typeof value !== 'number' || !Number.isFinite(value)) {
        throw new Error(`OAI_SKY_CONFIG_PATH ${configPath}: ${key} must be a finite number`)
      }
      ;(options as Record<string, unknown>)[key] = value
    }
  }
  const stringKeys = ['socketPath', 'socketName', 'tmpDir', 'wayluseBin'] as const
  for (const key of stringKeys) {
    const value = config[key]
    if (value !== undefined) {
      if (typeof value !== 'string') {
        throw new Error(`OAI_SKY_CONFIG_PATH ${configPath}: ${key} must be a string`)
      }
      ;(options as Record<string, unknown>)[key] = value
    }
  }
  if (config.enableAudio !== undefined) {
    if (typeof config.enableAudio !== 'boolean') {
      throw new Error(`OAI_SKY_CONFIG_PATH ${configPath}: enableAudio must be a boolean`)
    }
    options.enableAudio = config.enableAudio
  }
  if (config.desktopAppDirs !== undefined) {
    if (
      !Array.isArray(config.desktopAppDirs) ||
      config.desktopAppDirs.some((d) => typeof d !== 'string')
    ) {
      throw new Error(
        `OAI_SKY_CONFIG_PATH ${configPath}: desktopAppDirs must be an array of strings`,
      )
    }
    options.desktopAppDirs = config.desktopAppDirs as Array<string>
  }
  return options
}
