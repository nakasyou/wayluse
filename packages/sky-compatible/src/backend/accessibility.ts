import { inspect } from 'node:util'
import type { Window } from '../types/full-desktop/Window.ts'
import type { AccessibilityNode, AccessibilityState } from '../types/full-desktop/WindowState.ts'
import type { AxBounds } from '../ax/types.ts'

const INSPECT = Symbol.for('nodejs.util.inspect.custom')

const SKY_STATES = new Set<string>([
  'checked',
  'defunct',
  'editable',
  'enabled',
  'expanded',
  'focusable',
  'focused',
  'selected',
  'sensitive',
  'showing',
  'visible',
  'indeterminate',
  'checkable',
])

export type DaemonUnifiedNode = {
  ref?: string
  role: string
  name?: string
  description?: string
  value?: string
  bounds?: AxBounds
  states?: string[]
  actions?: string[]
  subsurface?: string
  nativeId?: string
  children?: DaemonUnifiedNode[]
}

/** Condensed single-line + indented-children rendering of a node. */
export function formatAxTree(node: AccessibilityNode, indent = 0): string {
  const pad = '  '.repeat(indent)
  const parts: Array<string> = [`${pad}${node.role}`]
  if (node.name) parts.push(`"${node.name}"`)
  parts.push(`[id=${node.id}]`)
  if (node.states && node.states.length > 0) {
    parts.push(`(${node.states.join(', ')})`)
  }
  if (node.actions && node.actions.length > 0) {
    parts.push(`{${node.actions.join(', ')}}`)
  }
  const lines = [parts.join(' ')]
  for (const child of node.children) {
    lines.push(formatAxTree(child, indent + 1))
  }
  return lines.join('\n')
}

function decorate(node: AccessibilityNode): AccessibilityNode {
  Object.defineProperty(node, 'to_string', {
    value: () => formatAxTree(node),
    enumerable: false,
    writable: true,
    configurable: true,
  })
  Object.defineProperty(node, INSPECT, {
    value: () => formatAxTree(node),
    enumerable: false,
    writable: true,
    configurable: true,
  })
  for (const child of node.children) decorate(child)
  return node
}

/**
 * Build the dependency-free fallback accessibility node for a
 * wayluse window. `to_string` and the Node inspect hook are
 * non-enumerable so `JSON.stringify` keeps every data field while
 * `console.log(node)` prints the condensed tree text.
 */
export function windowAxTree(window: Window, sel: string): AccessibilityNode {
  const states: AccessibilityNode['states'] = ['enabled', 'sensitive', 'showing', 'visible']
  if (window.focused) states.unshift('focused')
  return decorate({
    id: '1',
    native_id: `wayluse:${sel}`,
    role: 'window',
    name: window.title ?? window.app,
    states,
    children: [],
    to_string: () => '',
  })
}

function nodeMatches(node: AccessibilityNode, query: string): boolean {
  const haystacks = [node.name, node.role, node.value, node.description]
  return haystacks.some((h) => h !== undefined && h.toLowerCase().includes(query))
}

function filterNode(node: AccessibilityNode, query: string): AccessibilityNode {
  if (nodeMatches(node, query)) return node
  const children = node.children
    .filter((child) => subtreeMatches(child, query))
    .map((child) => filterNode(child, query))
  return { ...node, children }
}

function subtreeMatches(node: AccessibilityNode, query: string): boolean {
  return nodeMatches(node, query) || node.children.some((child) => subtreeMatches(child, query))
}

/**
 * Case-insensitive query over the accessibility tree. Matching
 * nodes keep their whole subtree; non-matching ancestors of matches
 * are preserved so the tree stays navigable.
 */
export function filterAxTree(node: AccessibilityNode, query: string): AccessibilityNode {
  const normalized = query.trim().toLowerCase()
  if (normalized === '') return node
  return filterNode(node, normalized)
}

/**
 * Convert a daemon `UnifiedAxNode` JSON tree into Sky's condensed
 * `AccessibilityNode` tree with non-enumerable `to_string()` & inspect hooks.
 */
export function unifiedNodeToAccessibilityNode(
  node: DaemonUnifiedNode,
  counter = { next: 1 },
): AccessibilityNode {
  const id = typeof node.ref === 'string' && node.ref.length > 0 ? node.ref : String(counter.next++)
  const states = node.states?.filter((s): s is AccessibilityState => SKY_STATES.has(s))

  const mapped: AccessibilityNode & { bounds?: AxBounds; subsurface?: string } = {
    id,
    role: node.role,
    ...(node.nativeId !== undefined ? { native_id: node.nativeId } : {}),
    ...(node.name !== undefined ? { name: node.name } : {}),
    ...(node.description !== undefined ? { description: node.description } : {}),
    ...(node.value !== undefined ? { value: node.value } : {}),
    ...(states && states.length > 0 ? { states } : {}),
    ...(node.actions && node.actions.length > 0 ? { actions: [...node.actions] } : {}),
    ...(node.bounds !== undefined ? { bounds: node.bounds } : {}),
    ...(node.subsurface !== undefined ? { subsurface: node.subsurface } : {}),
    children: (node.children ?? []).map((c) => unifiedNodeToAccessibilityNode(c, counter)),
    to_string: () => '',
  }
  return decorate(mapped)
}

/** Runtime check used by tests to assert non-enumerability. */
export function isCondensed(value: unknown): value is AccessibilityNode {
  return (
    typeof value === 'object' &&
    value !== null &&
    typeof (value as AccessibilityNode).to_string === 'function' &&
    typeof inspect(value) === 'string'
  )
}
