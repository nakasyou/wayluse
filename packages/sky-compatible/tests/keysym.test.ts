import { describe, expect, it } from 'vite-plus/test'
import { chordKey, keycodeForName, parseKeyChord } from '../src/backend/keysym.ts'

describe('keycodeForName', () => {
  it('maps X11 keysym names to evdev codes', () => {
    expect(keycodeForName('Control_L')).toBe(29)
    expect(keycodeForName('Shift_L')).toBe(42)
    expect(keycodeForName('Return')).toBe(28)
    expect(keycodeForName('Tab')).toBe(15)
    expect(keycodeForName('space')).toBe(57)
    expect(keycodeForName('F5')).toBe(63)
    expect(keycodeForName('Super_L')).toBe(125)
  })

  it('maps single characters including digits and letters', () => {
    expect(keycodeForName('a')).toBe(30)
    expect(keycodeForName('Z')).toBe(44)
    expect(keycodeForName('0')).toBe(11)
    expect(keycodeForName('5')).toBe(6)
    expect(keycodeForName('!')).toBe(2)
  })

  it('accepts common aliases case-insensitively', () => {
    expect(keycodeForName('ctrl')).toBe(29)
    expect(keycodeForName('Ctrl')).toBe(29)
    expect(keycodeForName('alt')).toBe(56)
    expect(keycodeForName('SHIFT')).toBe(42)
    expect(keycodeForName('esc')).toBe(1)
    expect(keycodeForName('enter')).toBe(28)
    expect(keycodeForName('RETURN')).toBe(28)
    expect(keycodeForName('tab')).toBe(15)
    expect(keycodeForName('volumeup')).toBe(115)
  })

  it('returns undefined for unknown names', () => {
    expect(keycodeForName('NoSuchKey')).toBeUndefined()
    expect(keycodeForName('')).toBeUndefined()
  })
})

describe('parseKeyChord', () => {
  it('parses single keys', () => {
    expect(parseKeyChord('a')).toEqual([30])
    expect(parseKeyChord('Return')).toEqual([28])
  })

  it('parses +-separated chords preserving order', () => {
    expect(parseKeyChord('Control_L+Shift_L+a')).toEqual([29, 42, 30])
    expect(parseKeyChord('Super_L+d')).toEqual([125, 32])
    expect(parseKeyChord('ctrl+alt+Delete')).toEqual([29, 56, 111])
  })

  it('ignores whitespace around +', () => {
    expect(parseKeyChord('Control_L + a')).toEqual([29, 30])
  })

  it('throws on empty key', () => {
    expect(() => parseKeyChord('')).toThrow('key must be a non-empty string')
    expect(() => parseKeyChord('   ')).toThrow('key must be a non-empty string')
  })

  it('throws on unknown chord members', () => {
    expect(() => parseKeyChord('Control_L+bogus')).toThrow(
      'unknown key "bogus" in chord "Control_L+bogus"',
    )
  })
})

describe('chordKey', () => {
  it('canonicalizes parsed chords', () => {
    expect(chordKey([29, 30])).toBe('29+30')
    expect(chordKey(parseKeyChord('ctrl+a'))).toBe(chordKey(parseKeyChord('Control_L+a')))
  })
})
