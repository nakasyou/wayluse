import type { AxState, UnifiedAxNode } from './types.ts'

export interface CdpAxValue {
  type?: string
  value?: unknown
}

export interface CdpAxProperty {
  name: string
  value?: CdpAxValue
}

export interface CdpAxNode {
  nodeId: string
  ignored?: boolean
  role?: CdpAxValue
  name?: CdpAxValue
  description?: CdpAxValue
  value?: CdpAxValue
  properties?: CdpAxProperty[]
  parentId?: string
  childIds?: string[]
  backendDOMNodeId?: number
  frameId?: string
}

export interface JsDialogInfo {
  id: string
  type: string
  message?: string
  defaultPrompt?: string
}

const ROLE_MAP: Record<string, string> = {
  RootWebArea: 'document',
  GenericContainer: 'generic',
  LayoutTable: 'table',
  LayoutTableRow: 'row',
  LayoutTableCell: 'cell',
  StaticText: 'static_text',
  LineBreak: 'static_text',
  TextField: 'textbox',
  SearchBox: 'searchbox',
  ComboBoxGrouping: 'combobox',
  ComboBoxMenuButton: 'combobox',
  TextFieldWithComboBox: 'combobox',
  CheckBox: 'checkbox',
  RadioButton: 'radio',
  ToggleButton: 'switch',
  PopUpButton: 'combobox',
  MenuListPopup: 'listbox',
  MenuListOption: 'option',
  ListBox: 'listbox',
  ListBoxOption: 'option',
  ListItem: 'listitem',
  DisclosureTriangle: 'button',
  Iframe: 'iframe',
}

const IGNORED_ROLES = new Set(['InlineTextBox', 'Ignored'])

const CLICKABLE_ROLES = new Set([
  'button',
  'link',
  'checkbox',
  'radio',
  'switch',
  'tab',
  'menuitem',
  'menuitemcheckbox',
  'menuitemradio',
  'option',
  'treeitem',
  'combobox',
])

const EDITABLE_ROLES = new Set(['textbox', 'searchbox', 'textarea', 'combobox', 'spinbutton'])

function normalizeRole(rawRole?: string): string {
  if (!rawRole) return 'generic'
  if (ROLE_MAP[rawRole]) return ROLE_MAP[rawRole]!
  return rawRole.charAt(0).toLowerCase() + rawRole.slice(1)
}

function propBool(props: CdpAxProperty[] | undefined, name: string): boolean | undefined {
  const prop = props?.find((p) => p.name === name)
  if (!prop?.value) return undefined
  if (typeof prop.value.value === 'boolean') return prop.value.value
  if (prop.value.value === 'true') return true
  if (prop.value.value === 'false') return false
  return undefined
}

function propNum(props: CdpAxProperty[] | undefined, name: string): number | undefined {
  const prop = props?.find((p) => p.name === name)
  return typeof prop?.value?.value === 'number' ? prop.value.value : undefined
}

function strVal(v?: CdpAxValue): string | undefined {
  if (!v || v.value === undefined || v.value === null) return undefined
  const s =
    typeof v.value === 'string'
      ? v.value
      : typeof v.value === 'number' || typeof v.value === 'boolean'
        ? String(v.value)
        : JSON.stringify(v.value)
  return s.length > 0 ? s : undefined
}

/**
 * Convert a flat CDP `Accessibility.getFullAXTree` node array into a
 * normalized `UnifiedAxNode` hierarchy.
 */
export function buildUnifiedTreeFromCdp(nodes: CdpAxNode[]): UnifiedAxNode {
  if (nodes.length === 0) {
    return { role: 'document', children: [] }
  }

  const byId = new Map<string, CdpAxNode>()
  for (const n of nodes) byId.set(n.nodeId, n)

  const rootCdp = nodes.find((n) => !n.parentId || !byId.has(n.parentId)) ?? nodes[0]!

  const convert = (cdpNode: CdpAxNode): UnifiedAxNode[] => {
    const rawRole = typeof cdpNode.role?.value === 'string' ? cdpNode.role.value : undefined
    if (IGNORED_ROLES.has(rawRole ?? '')) return []

    const children: UnifiedAxNode[] = []
    for (const cid of cdpNode.childIds ?? []) {
      const child = byId.get(cid)
      if (child) children.push(...convert(child))
    }

    if (cdpNode.ignored) {
      return children
    }

    const role = normalizeRole(rawRole)
    const name = strVal(cdpNode.name)
    const value = strVal(cdpNode.value)
    const description = strVal(cdpNode.description)
    const level = propNum(cdpNode.properties, 'level')

    // Skip empty text leaves
    if (role === 'static_text' && !name && !value) {
      return children
    }

    const states: AxState[] = []
    if (propBool(cdpNode.properties, 'focused')) states.push('focused')
    if (propBool(cdpNode.properties, 'focusable')) states.push('focusable')
    if (propBool(cdpNode.properties, 'editable') || EDITABLE_ROLES.has(role)) {
      states.push('editable')
    }
    const disabled = propBool(cdpNode.properties, 'disabled')
    if (disabled) states.push('disabled')
    else states.push('enabled')
    if (propBool(cdpNode.properties, 'checked')) states.push('checked')
    if (propBool(cdpNode.properties, 'expanded')) states.push('expanded')
    if (propBool(cdpNode.properties, 'selected')) states.push('selected')
    if (propBool(cdpNode.properties, 'required')) states.push('required')
    if (propBool(cdpNode.properties, 'readonly')) states.push('readonly')

    const actions: string[] = []
    if (!disabled) {
      if (CLICKABLE_ROLES.has(role)) actions.push('click')
      if (EDITABLE_ROLES.has(role) && !states.includes('readonly')) actions.push('set_value')
      if (role === 'checkbox' || role === 'switch') actions.push('toggle')
      if (role === 'combobox' || role === 'listbox') actions.push('select')
    }

    const node: UnifiedAxNode = {
      role,
      ...(name !== undefined ? { name } : {}),
      ...(value !== undefined ? { value } : {}),
      ...(description !== undefined ? { description } : {}),
      ...(level !== undefined ? { level } : {}),
      ...(states.length > 0 ? { states } : {}),
      ...(actions.length > 0 ? { actions } : {}),
      ...(cdpNode.backendDOMNodeId !== undefined
        ? { backendDOMNodeId: cdpNode.backendDOMNodeId }
        : {}),
      ...(cdpNode.frameId !== undefined ? { frameId: cdpNode.frameId } : {}),
      ...(children.length > 0 ? { children } : {}),
    }
    return [node]
  }

  const converted = convert(rootCdp)
  if (converted.length === 1) return converted[0]!
  return {
    role: 'document',
    children: converted,
  }
}

/** Synthesize a blocking modal subtree for an active JavaScript dialog. */
export function buildJsDialogModal(dialog: JsDialogInfo, snapshotId: string): UnifiedAxNode {
  const buttons: UnifiedAxNode[] = []
  if (dialog.type === 'prompt') {
    buttons.push({
      ref: `@${snapshotId}:d_input`,
      role: 'textbox',
      name: 'Prompt input',
      value: dialog.defaultPrompt ?? '',
      states: ['editable', 'enabled', 'focused'],
      actions: ['set_value'],
      nativeId: `js-dialog:${dialog.id}:prompt`,
    })
  }
  if (dialog.type === 'confirm' || dialog.type === 'prompt' || dialog.type === 'beforeunload') {
    buttons.push({
      ref: `@${snapshotId}:d_cancel`,
      role: 'button',
      name: 'Cancel',
      states: ['enabled'],
      actions: ['click'],
      nativeId: `js-dialog:${dialog.id}:dismiss`,
    })
  }
  buttons.push({
    ref: `@${snapshotId}:d_ok`,
    role: 'button',
    name: 'OK',
    states: ['enabled'],
    actions: ['click'],
    nativeId: `js-dialog:${dialog.id}:accept`,
  })

  return {
    ref: `@${snapshotId}:d0`,
    role: 'dialog',
    name: dialog.message ?? `JavaScript ${dialog.type}`,
    states: ['blocking', 'enabled'],
    nativeId: `js-dialog:${dialog.id}`,
    children: buttons,
  }
}
