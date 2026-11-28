import { describe, expect, it } from 'vite-plus/test'
import {
  DEFAULT_AUDIO_MS,
  MAX_AUDIO_MS,
  MIN_AUDIO_MS,
  validateMaxDuration,
} from '../src/backend/audio.ts'
import { makeClient } from './helpers.ts'

describe('validateMaxDuration', () => {
  it('accepts the documented 100..300000 range with 60000 default', () => {
    expect(validateMaxDuration(undefined)).toBe(DEFAULT_AUDIO_MS)
    expect(validateMaxDuration(100)).toBe(100)
    expect(validateMaxDuration(300_000)).toBe(300_000)
    expect(MIN_AUDIO_MS).toBe(100)
    expect(MAX_AUDIO_MS).toBe(300_000)
  })

  it('rejects out-of-range and non-finite values', async () => {
    for (const value of [0, 99, 300_001, Number.POSITIVE_INFINITY, NaN]) {
      expect(() => validateMaxDuration(value)).toThrow(
        'max_duration_ms must be between 100 and 300000',
      )
    }
  })
})

describe('audio gating', () => {
  it('omits audio methods unless enableAudio is set', () => {
    const { client } = makeClient({ enableAudio: false })
    expect(client.start_audio_recording).toBeUndefined()
    expect(client.stop_audio_recording).toBeUndefined()
  })

  it('attaches audio methods when enableAudio is true', () => {
    const { client } = makeClient({ enableAudio: true })
    expect(typeof client.start_audio_recording).toBe('function')
    expect(typeof client.stop_audio_recording).toBe('function')
  })

  it('stop without start throws a clear error', async () => {
    const { client } = makeClient({ enableAudio: true })
    await expect(client.stop_audio_recording!()).rejects.toThrow('no audio recording in progress')
  })
})
