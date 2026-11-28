import { readFile, readdir } from 'node:fs/promises'
import { basename, join } from 'node:path'
import type { Screenshot } from '../types/full-desktop/Screenshot.ts'
import type { CommandRunner } from './sys.ts'

/**
 * Transcode a PNG file to JPEG next to the original and return a
 * sky-compatible Screenshot. Prefers `ffmpeg`, falls back to
 * `magick` then `convert`; throws when no transcoder is available.
 */
export async function pngToJpeg(runner: CommandRunner, pngPath: string): Promise<Screenshot> {
  const jpgPath = pngPath.replace(/\.png$/i, '') + '.jpg'
  const attempts: Array<[string, Array<string>]> = [
    ['ffmpeg', ['-y', '-loglevel', 'error', '-i', pngPath, '-q:v', '3', jpgPath]],
    ['magick', [pngPath, '-quality', '92', jpgPath]],
    ['convert', [pngPath, '-quality', '92', jpgPath]],
  ]
  let lastErr: unknown
  for (const [cmd, args] of attempts) {
    try {
      const res = await runner(cmd, args)
      if (res.code === 0) {
        const bytes = new Uint8Array(await readFile(jpgPath))
        return {
          filepath: jpgPath,
          bytes,
          data_url: `data:image/jpeg;base64,${Buffer.from(bytes).toString('base64')}`,
        }
      }
      lastErr = new Error(
        `${cmd} exited ${res.code}: ${Buffer.from(res.stderr).toString('utf8').trim()}`,
      )
    } catch (err) {
      lastErr = err
    }
  }
  throw new Error(
    `cannot transcode ${basename(pngPath)} to JPEG (tried ffmpeg, magick, convert): ${(lastErr as Error)?.message ?? lastErr}`,
  )
}

/**
 * Collect PNGs produced by `wayluse screen <path>`: either the exact
 * path or, for multi-output captures, `<stem>-*.png` siblings.
 */
export async function collectScreenPngs(dir: string, stem: string): Promise<Array<string>> {
  const names = await readdir(dir)
  const exact = `${stem}.png`
  const out: Array<string> = []
  if (names.includes(exact)) out.push(join(dir, exact))
  const prefixed = names.filter((n) => n.startsWith(`${stem}-`) && n.endsWith('.png')).sort()
  out.push(...prefixed.map((n) => join(dir, n)))
  return out
}
