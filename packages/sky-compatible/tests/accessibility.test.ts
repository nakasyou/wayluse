import { inspect } from 'node:util'
import { describe, expect, it } from 'vite-plus/test'
import type { AccessibilityNode } from '../src/types/full-desktop/WindowState.ts'
import type { Window } from '../src/types/full-desktop/Window.ts'
import { filterAxTree, formatAxTree, windowAxTree } from '../src/backend/accessibility.ts'

const window: Window = {
  id: 1_000_010,
  app: 'foot',
  title: 'terminal',
  width: 800,
  height: 600,
  focused: true,
  modal: false,
}

describe('windowAxTree', () => {
  it('builds the fallback window node', () => {
    const node = windowAxTree(window, '1:10')
    expect(node.id).toBe('1')
    expect(node.native_id).toBe('wayluse:1:10')
    expect(node.role).toBe('window')
    expect(node.name).toBe('terminal')
    expect(node.states).toContain('focused')
    expect(node.states).toContain('enabled')
    expect(node.children).toEqual([])
  })

  it('falls back to app for the name and omits focused when unfocused', () => {
    const node = windowAxTree({ ...window, focused: false, title: undefined }, '2:5')
    expect(node.name).toBe('foot')
    expect(node.states).not.toContain('focused')
  })

  it('prints condensed text via to_string and console inspect', () => {
    const node = windowAxTree(window, '1:10')
    expect(node.to_string()).toBe(formatAxTree(node))
    expect(node.to_string()).toContain('window "terminal"')
    expect(inspect(node)).toBe(formatAxTree(node))
  })

  it('keeps to_string and inspect hook out of JSON output', () => {
    const node = windowAxTree(window, '1:10')
    const parsed = JSON.parse(JSON.stringify(node)) as Record<string, unknown>
    expect(parsed.id).toBe('1')
    expect(parsed.native_id).toBe('wayluse:1:10')
    expect(parsed).not.toHaveProperty('to_string')
    expect(Object.keys(node)).not.toContain('to_string')
    for (const symbol of Object.getOwnPropertySymbols(node)) {
      expect(Object.getOwnPropertyDescriptor(node, symbol)?.enumerable).toBe(false)
    }
  })
})

describe('filterAxTree', () => {
  const tree: AccessibilityNode = {
    id: '1',
    role: 'window',
    name: 'app',
    children: [
      { id: '2', role: 'button', name: 'Save', children: [], to_string: () => '' },
      {
        id: '3',
        role: 'panel',
        children: [{ id: '4', role: 'text', name: 'editor', children: [], to_string: () => '' }],
        to_string: () => '',
      },
    ],
    to_string: () => '',
  }

  it('matches case-insensitively and preserves ancestors', () => {
    const filtered = filterAxTree(tree, 'EDITOR')
    expect(filtered.children).toHaveLength(1)
    expect(filtered.children[0]!.id).toBe('3')
    expect(filtered.children[0]!.children[0]!.id).toBe('4')
  })

  it('returns the whole tree for blank queries', () => {
    expect(filterAxTree(tree, '   ')).toBe(tree)
  })

  it('keeps matching nodes with their subtrees', () => {
    const filtered = filterAxTree(tree, 'save')
    expect(filtered.children.map((c) => c.id)).toEqual(['2'])
  })
})
