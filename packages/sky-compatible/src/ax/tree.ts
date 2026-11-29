import {
  AxError,
  type AxBounds,
  type AxTarget,
  type SnapshotEnvelope,
  type SnapshotOptions,
  type SurfaceInfo,
  type UnifiedAxNode,
} from './types.ts'

const INSPECT = Symbol.for('nodejs.util.inspect.custom')

const INTERACTIVE_ROLES = new Set([
  'button',
  'link',
  'textbox',
  'searchbox',
  'textarea',
  'combobox',
  'listbox',
  'option',
  'checkbox',
  'radio',
  'switch',
  'slider',
  'spinbutton',
  'tab',
  'menuitem',
  'menuitemcheckbox',
  'menuitemradio',
  'treeitem',
  'gridcell',
  'push_button',
  'toggle_button',
  'check_box',
  'radio_button',
  'text',
  'entry',
  'password_text',
  'combo_box',
  'menu_item',
  'page_tab',
  'slider',
  'spin_button',
])

const CONTEXT_ROLES = new Set([
  'heading',
  'dialog',
  'alertdialog',
  'window',
  'frame',
  'main',
  'navigation',
  'banner',
  'form',
  'search',
  'iframe',
  'document',
  'web_document',
])

const COMPACTABLE_ROLES = new Set([
  'generic',
  'group',
  'panel',
  'section',
  'none',
  'presentation',
  'div',
  'span',
  'filler',
])

export interface ParsedRef {
  snapshotId?: string
  nodeId: string
  raw: string
}

/** Parse `@k7p:4`, `@4`, `k7p:4`, or `4` into `{ snapshotId?, nodeId }`. */
export function parseRef(input: string): ParsedRef | null {
  const trimmed = input.trim()
  const body = trimmed.startsWith('@') ? trimmed.slice(1) : trimmed
  if (body.length === 0) return null
  const colon = body.indexOf(':')
  if (colon >= 0) {
    const snap = body.slice(0, colon)
    const id = body.slice(colon + 1)
    if (!snap || !id || /\s/.test(snap) || /\s/.test(id)) return null
    return { snapshotId: snap, nodeId: id, raw: trimmed }
  }
  if (/^[a-zA-Z0-9_-]+$/.test(body)) {
    return { nodeId: body, raw: trimmed }
  }
  return null
}

export function isInteractiveNode(node: UnifiedAxNode): boolean {
  const role = node.role.toLowerCase()
  if (INTERACTIVE_ROLES.has(role)) return true
  if (node.actions && node.actions.length > 0) return true
  if (node.states?.includes('editable') || node.states?.includes('focusable')) return true
  return false
}

function isContextNode(node: UnifiedAxNode): boolean {
  const role = node.role.toLowerCase()
  if (CONTEXT_ROLES.has(role)) return true
  if (node.subsurface) return true
  return false
}

function isCompactableWrapper(node: UnifiedAxNode): boolean {
  const role = node.role.toLowerCase()
  if (!COMPACTABLE_ROLES.has(role)) return false
  if (node.name && node.name.trim() !== '') return false
  if (node.value && node.value.trim() !== '') return false
  if (node.actions && node.actions.length > 0) return false
  if (node.subsurface) return false
  return true
}

function filterInteractive(node: UnifiedAxNode, isRoot = false): UnifiedAxNode | null {
  const children = (node.children ?? [])
    .map((c) => filterInteractive(c, false))
    .filter((c): c is UnifiedAxNode => c !== null)

  const keep = isRoot || isInteractiveNode(node) || isContextNode(node) || children.length > 0
  if (!keep) return null

  return {
    ...node,
    children: children.length > 0 ? children : undefined,
  }
}

function compactWrappers(node: UnifiedAxNode, isRoot = false): UnifiedAxNode[] {
  const compactedChildren: UnifiedAxNode[] = []
  for (const child of node.children ?? []) {
    compactedChildren.push(...compactWrappers(child, false))
  }
  if (!isRoot && isCompactableWrapper(node)) {
    return compactedChildren
  }
  return [
    {
      ...node,
      children: compactedChildren.length > 0 ? compactedChildren : undefined,
    },
  ]
}

function countDescendants(node: UnifiedAxNode): number {
  let count = 0
  for (const child of node.children ?? []) {
    count += 1 + countDescendants(child)
  }
  return count
}

function applySkeleton(node: UnifiedAxNode, maxDepth: number, depth = 0): UnifiedAxNode {
  const children = node.children ?? []
  if (depth >= maxDepth && children.length > 0) {
    return {
      ...node,
      children: undefined,
      omitted_children: countDescendants(node),
    }
  }
  return {
    ...node,
    children:
      children.length > 0 ? children.map((c) => applySkeleton(c, maxDepth, depth + 1)) : undefined,
  }
}

function nodeMatchesQuery(node: UnifiedAxNode, q: string): boolean {
  const fields = [node.name, node.role, node.value, node.description, node.subsurface]
  return fields.some((f) => f !== undefined && f.toLowerCase().includes(q))
}

function subtreeMatchesQuery(node: UnifiedAxNode, q: string): boolean {
  return (
    nodeMatchesQuery(node, q) ||
    (node.children ?? []).some((child) => subtreeMatchesQuery(child, q))
  )
}

function applyQuery(node: UnifiedAxNode, q: string): UnifiedAxNode {
  if (nodeMatchesQuery(node, q)) return node
  const children = (node.children ?? [])
    .filter((c) => subtreeMatchesQuery(c, q))
    .map((c) => applyQuery(c, q))
  return {
    ...node,
    children: children.length > 0 ? children : undefined,
  }
}

function findNodeByRef(node: UnifiedAxNode, refOrId: string): UnifiedAxNode | undefined {
  const parsed = parseRef(refOrId)
  const targetId = parsed?.nodeId ?? refOrId
  if (node.ref) {
    const nodeParsed = parseRef(node.ref)
    if (node.ref === refOrId || nodeParsed?.nodeId === targetId) return node
  }
  for (const child of node.children ?? []) {
    const found = findNodeByRef(child, refOrId)
    if (found) return found
  }
  return undefined
}

function nodeSignature(node: UnifiedAxNode): string {
  return `${node.role}|${node.name ?? ''}|${node.value ?? ''}|${(node.states ?? []).join(',')}`
}

function computeDiffTree(
  current: UnifiedAxNode,
  previous: UnifiedAxNode | undefined,
  isRoot = false,
): UnifiedAxNode | null {
  if (!previous) {
    return { ...current, diff: 'added' }
  }
  const prevChildren = previous.children ?? []
  const currChildren = current.children ?? []
  const diffChildren: UnifiedAxNode[] = []

  for (let i = 0; i < currChildren.length; i += 1) {
    const currChild = currChildren[i]!
    const prevChild =
      prevChildren.find(
        (p) =>
          p.role === currChild.role &&
          (p.name ?? '') === (currChild.name ?? '') &&
          (p.nativeId ?? '') === (currChild.nativeId ?? ''),
      ) ?? prevChildren[i]
    const childDiff = computeDiffTree(currChild, prevChild, false)
    if (childDiff) diffChildren.push(childDiff)
  }

  const selfChanged = nodeSignature(current) !== nodeSignature(previous)
  if (!isRoot && !selfChanged && diffChildren.length === 0) {
    return null
  }
  return {
    ...current,
    ...(selfChanged ? { diff: 'changed' as const } : {}),
    children: diffChildren.length > 0 ? diffChildren : undefined,
  }
}

/** Assign `@<snapshotId>:<n>` refs to addressable nodes in pre-order. */
export function assignSnapshotRefs(
  node: UnifiedAxNode,
  snapshotId: string,
  counter: { next: number } = { next: 1 },
  prefix = '',
): UnifiedAxNode {
  const shouldRef =
    isInteractiveNode(node) ||
    node.role === 'heading' ||
    node.role === 'dialog' ||
    node.role === 'alertdialog' ||
    Boolean(node.subsurface)
  const ref = shouldRef ? `@${snapshotId}:${prefix}${counter.next++}` : node.ref
  const children = node.children?.map((c) => assignSnapshotRefs(c, snapshotId, counter, prefix))
  return {
    ...node,
    ...(ref ? { ref } : {}),
    ...(children && children.length > 0 ? { children } : {}),
  }
}

export function transformTree(
  rawTree: UnifiedAxNode,
  options: SnapshotOptions = {},
  previousTree?: UnifiedAxNode,
): UnifiedAxNode {
  let tree = rawTree

  if (options.root) {
    const sub = findNodeByRef(tree, options.root)
    if (!sub) {
      throw new AxError('STALE_REF', `Root ref ${options.root} not found in snapshot`, {
        retryable: true,
      })
    }
    tree = sub
  }

  if (options.query && options.query.trim() !== '') {
    tree = applyQuery(tree, options.query.trim().toLowerCase())
  }

  if (options.interactive) {
    tree = filterInteractive(tree, true) ?? { ...tree, children: undefined }
  }

  if (options.compact !== false) {
    tree = compactWrappers(tree, true)[0] ?? tree
  }

  if (options.skeleton !== undefined && options.skeleton !== false) {
    const depth = typeof options.skeleton === 'number' ? options.skeleton : 3
    tree = applySkeleton(tree, depth)
  }

  if (options.diff && previousTree && !options.disableDiffing) {
    tree = computeDiffTree(tree, previousTree, true) ?? { ...tree, children: undefined }
  }

  return tree
}

export function formatUnifiedNode(node: UnifiedAxNode, indent = 0): string {
  const pad = '  '.repeat(indent)
  const prefix = node.diff === 'added' ? '+ ' : node.diff === 'changed' ? '~ ' : '- '
  const parts: string[] = [`${pad}${prefix}${node.role}`]
  if (node.name) parts.push(JSON.stringify(node.name))
  if (node.ref) parts.push(`[${node.ref}]`)
  if (node.level !== undefined) parts.push(`[lvl=${node.level}]`)
  if (node.states && node.states.length > 0) parts.push(`(${node.states.join(', ')})`)
  if (node.value !== undefined && node.value !== '') parts.push(`val=${JSON.stringify(node.value)}`)
  if (node.actions && node.actions.length > 0) parts.push(`{${node.actions.join(', ')}}`)
  if (node.subsurface) parts.push(`[subsurface=${node.subsurface}]`)
  if (node.omitted_children !== undefined && node.omitted_children > 0) {
    parts.push(`[+${node.omitted_children} children]`)
  }
  const lines = [parts.join(' ')]
  for (const child of node.children ?? []) {
    lines.push(formatUnifiedNode(child, indent + 1))
  }
  return lines.join('\n')
}

export function formatSnapshotEnvelope(envelope: SnapshotEnvelope): string {
  const headerParts = [
    `# surface=${envelope.surface.id}`,
    `snap=${envelope.snapshot_id}`,
    `epoch=${envelope.surface.epoch}`,
    ...(envelope.surface.url ? [`url=${JSON.stringify(envelope.surface.url)}`] : []),
    `title=${JSON.stringify(envelope.surface.title)}`,
    `viewport=${envelope.surface.viewport.width}x${envelope.surface.viewport.height}`,
    ...(envelope.diff_from ? [`diff_from=${envelope.diff_from}`] : []),
  ]
  const lines = [headerParts.join(' ')]
  for (const modal of envelope.modals) {
    lines.push(`! modal ${formatUnifiedNode(modal, 0).replace(/^- /, '')}`)
  }
  lines.push(formatUnifiedNode(envelope.tree, 0))
  return lines.join('\n')
}

export function decorateSnapshotEnvelope(
  envelope: Omit<SnapshotEnvelope, 'to_string'>,
): SnapshotEnvelope {
  const full: SnapshotEnvelope = {
    ...envelope,
    to_string: () => '',
  }
  Object.defineProperty(full, 'to_string', {
    value: () => formatSnapshotEnvelope(full),
    enumerable: false,
    writable: true,
    configurable: true,
  })
  Object.defineProperty(full, INSPECT, {
    value: () => formatSnapshotEnvelope(full),
    enumerable: false,
    writable: true,
    configurable: true,
  })
  return full
}

export interface StoredNodeEntry {
  node: UnifiedAxNode
  surfaceId: string
  snapshotId: string
  epoch: string
  fingerprint: string
  bounds?: AxBounds
}

export interface StoredSnapshot {
  snapshotId: string
  surfaceId: string
  epoch: string
  tree: UnifiedAxNode
  modals: UnifiedAxNode[]
  nodesById: Map<string, StoredNodeEntry>
}

let snapCounter = 1
export function nextSnapshotId(): string {
  const val = (snapCounter++).toString(36)
  return `s${val.padStart(3, '0')}`
}

/**
 * Stores snapshots per surface and enforces fail-closed `@snap:id` and `@id`
 * provenance checks against `surface.epoch`.
 */
export class SnapshotStore {
  private bySnapId = new Map<string, StoredSnapshot>()
  private latestBySurface = new Map<string, StoredSnapshot>()
  private maxSnapshots: number

  constructor(maxSnapshots = 64) {
    this.maxSnapshots = maxSnapshots
  }

  record(
    surface: SurfaceInfo,
    snapshotId: string,
    tree: UnifiedAxNode,
    modals: UnifiedAxNode[] = [],
  ): StoredSnapshot {
    const nodesById = new Map<string, StoredNodeEntry>()
    const indexNode = (node: UnifiedAxNode) => {
      if (node.ref) {
        const parsed = parseRef(node.ref)
        if (parsed) {
          nodesById.set(parsed.nodeId, {
            node,
            surfaceId: surface.id,
            snapshotId,
            epoch: surface.epoch,
            fingerprint: `${node.role}|${node.name ?? ''}`,
            bounds: node.bounds,
          })
        }
      }
      for (const child of node.children ?? []) indexNode(child)
    }
    for (const modal of modals) indexNode(modal)
    indexNode(tree)

    const entry: StoredSnapshot = {
      snapshotId,
      surfaceId: surface.id,
      epoch: surface.epoch,
      tree,
      modals,
      nodesById,
    }
    this.bySnapId.set(snapshotId, entry)
    this.latestBySurface.set(surface.id, entry)

    if (this.bySnapId.size > this.maxSnapshots) {
      const oldest = this.bySnapId.keys().next().value
      if (oldest && oldest !== snapshotId) this.bySnapId.delete(oldest)
    }
    return entry
  }

  latestForSurface(surfaceId: string): StoredSnapshot | undefined {
    return this.latestBySurface.get(surfaceId)
  }

  surfaceForSnapshot(snapshotId: string): string | undefined {
    return this.bySnapId.get(snapshotId)?.surfaceId
  }

  resolveRef(refStr: string, surfaceId?: string, currentEpoch?: string): StoredNodeEntry {
    const parsed = parseRef(refStr)
    if (!parsed) {
      throw new AxError('INVALID_ARGS', `Invalid ref syntax: ${JSON.stringify(refStr)}`)
    }
    const snap = parsed.snapshotId
      ? this.bySnapId.get(parsed.snapshotId)
      : surfaceId
        ? this.latestBySurface.get(surfaceId)
        : undefined
    if (!snap) {
      throw new AxError(
        'STALE_REF',
        parsed.snapshotId
          ? `Snapshot ${parsed.snapshotId} not found or expired`
          : `No snapshot recorded for surface ${surfaceId ?? '(unspecified)'}`,
        { retryable: true },
      )
    }
    if (surfaceId && snap.surfaceId !== surfaceId) {
      throw new AxError(
        'STALE_REF',
        `Ref ${refStr} belongs to surface ${snap.surfaceId}, not ${surfaceId}`,
      )
    }
    if (currentEpoch !== undefined && snap.epoch !== currentEpoch) {
      throw new AxError(
        'STALE_EPOCH',
        `Snapshot ${snap.snapshotId} epoch (${snap.epoch}) no longer matches current epoch (${currentEpoch}); re-snapshot before acting`,
        { retryable: true },
      )
    }
    const found = snap.nodesById.get(parsed.nodeId)
    if (!found) {
      throw new AxError('STALE_REF', `Element ${refStr} not found in snapshot ${snap.snapshotId}`, {
        retryable: true,
      })
    }
    return found
  }
}

export type ResolvedTarget =
  | { kind: 'node'; entry: StoredNodeEntry }
  | { kind: 'point'; x: number; y: number }

function matchRoleQuery(
  node: UnifiedAxNode,
  query: { role: string; name?: string | RegExp; exact?: boolean },
  out: UnifiedAxNode[],
): void {
  if (node.role.toLowerCase() === query.role.toLowerCase()) {
    if (query.name === undefined) {
      out.push(node)
    } else if (typeof query.name === 'string') {
      const n = node.name ?? ''
      const matched = query.exact
        ? n === query.name
        : n.toLowerCase().includes(query.name.toLowerCase())
      if (matched) out.push(node)
    } else if (query.name.test(node.name ?? '')) {
      out.push(node)
    }
  }
  for (const child of node.children ?? []) {
    matchRoleQuery(child, query, out)
  }
}

export function resolveAxTarget(
  store: SnapshotStore,
  target: AxTarget,
  surfaceId: string,
  currentEpoch?: string,
): ResolvedTarget {
  if (Array.isArray(target)) {
    const [x, y] = target
    if (!Number.isFinite(x) || !Number.isFinite(y)) {
      throw new AxError('INVALID_ARGS', 'Coordinate target [x, y] must be finite numbers')
    }
    return { kind: 'point', x, y }
  }
  if (typeof target === 'number') {
    return {
      kind: 'node',
      entry: store.resolveRef(`@${target}`, surfaceId, currentEpoch),
    }
  }
  if (typeof target === 'string') {
    const coordMatch = target.trim().match(/^(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)$/)
    if (coordMatch) {
      return {
        kind: 'point',
        x: Number(coordMatch[1]),
        y: Number(coordMatch[2]),
      }
    }
    const roleMatch = target
      .trim()
      .match(/^role:([a-zA-Z0-9_-]+)(?:\[name=(?:"([^"]*)"|'([^']*)')\])?$/)
    if (roleMatch) {
      const role = roleMatch[1]!
      const name = roleMatch[2] ?? roleMatch[3]
      return resolveAxTarget(
        store,
        { role, ...(name !== undefined ? { name } : {}) },
        surfaceId,
        currentEpoch,
      )
    }
    return {
      kind: 'node',
      entry: store.resolveRef(target, surfaceId, currentEpoch),
    }
  }
  // Object locator: { role, name?, exact? }
  const snap = store.latestForSurface(surfaceId)
  if (!snap) {
    throw new AxError('STALE_REF', `No snapshot available for surface ${surfaceId}`, {
      retryable: true,
    })
  }
  if (currentEpoch !== undefined && snap.epoch !== currentEpoch) {
    throw new AxError(
      'STALE_EPOCH',
      `Snapshot ${snap.snapshotId} is stale; take a fresh snapshot before locating by role`,
      { retryable: true },
    )
  }
  const matches: UnifiedAxNode[] = []
  for (const modal of snap.modals) matchRoleQuery(modal, target, matches)
  matchRoleQuery(snap.tree, target, matches)
  if (matches.length === 0) {
    throw new AxError('STALE_REF', `No element matched role=${target.role}`, { retryable: true })
  }
  if (matches.length > 1) {
    throw new AxError(
      'AMBIGUOUS_TARGET',
      `Locator role=${target.role} matched ${matches.length} elements (${matches
        .slice(0, 4)
        .map((m) => m.ref ?? m.name ?? m.role)
        .join(', ')}); use a specific @ref`,
    )
  }
  const matched = matches[0]!
  if (!matched.ref) {
    throw new AxError('NOT_ACTIONABLE', `Matched ${matched.role} has no addressable ref`)
  }
  return {
    kind: 'node',
    entry: store.resolveRef(matched.ref, surfaceId, currentEpoch),
  }
}
