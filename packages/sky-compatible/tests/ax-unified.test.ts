import { describe, expect, it } from 'vite-plus/test'
import {
  AxError,
  BrowserAxScope,
  ConnectBrowserBridge,
  buildJsDialogModal,
  buildUnifiedTreeFromCdp,
  parseRef,
  SnapshotStore,
  transformTree,
  UnifiedControlPlane,
  WayluseClient,
  type BrowserBridgeLike,
  type CdpAxNode,
  type FullDesktopComputerUseClient,
} from '../src/index.ts'
import { parseCliArgs } from '../src/cli.ts'
import { windowId } from '../src/backend/windows.ts'
import type { Window } from '../src/types/full-desktop/Window.ts'
import { fakeTransport, makeClient } from './helpers.ts'

describe('Unified AX Tree & SnapshotStore', () => {
  it('parses @snap:id, @id, and bare ids', () => {
    expect(parseRef('@s001:4')).toEqual({ snapshotId: 's001', nodeId: '4', raw: '@s001:4' })
    expect(parseRef('@12')).toEqual({ nodeId: '12', raw: '@12' })
    expect(parseRef('s001:d_ok')).toEqual({ snapshotId: 's001', nodeId: 'd_ok', raw: 's001:d_ok' })
    expect(parseRef('')).toBeNull()
  })

  it('enforces fail-closed epoch and snapshot checks', () => {
    const store = new SnapshotStore()
    store.record(
      {
        id: 'tab:7',
        kind: 'tab',
        backend: 'cdp',
        title: 'Login',
        viewport: { width: 1280, height: 800 },
        epoch: 'frame1:loader1',
      },
      's001',
      {
        role: 'document',
        children: [{ ref: '@s001:1', role: 'button', name: 'Sign in', actions: ['click'] }],
      },
    )

    const ok = store.resolveRef('@s001:1', 'tab:7', 'frame1:loader1')
    expect(ok.node.name).toBe('Sign in')

    // Bare ref resolves to latest snapshot for surface
    expect(store.resolveRef('@1', 'tab:7', 'frame1:loader1').snapshotId).toBe('s001')

    // Epoch mismatch fails closed with STALE_EPOCH
    expect(() => store.resolveRef('@s001:1', 'tab:7', 'frame1:loader2')).toThrowError(AxError)
    try {
      store.resolveRef('@s001:1', 'tab:7', 'frame1:loader2')
    } catch (err) {
      expect((err as AxError).code).toBe('STALE_EPOCH')
      expect((err as AxError).retryable).toBe(true)
    }
  })

  it('converts CDP AX tree, compacts wrappers, filters interactive, and diffs', () => {
    const cdpNodes: CdpAxNode[] = [
      {
        nodeId: '1',
        role: { value: 'RootWebArea' },
        name: { value: 'App' },
        childIds: ['2'],
      },
      {
        nodeId: '2',
        parentId: '1',
        role: { value: 'GenericContainer' },
        childIds: ['3', '4', '5'],
      },
      {
        nodeId: '3',
        parentId: '2',
        role: { value: 'StaticText' },
        name: { value: 'Decorative text' },
      },
      {
        nodeId: '4',
        parentId: '2',
        role: { value: 'TextField' },
        name: { value: 'Email' },
        backendDOMNodeId: 101,
        properties: [{ name: 'editable', value: { value: true } }],
      },
      {
        nodeId: '5',
        parentId: '2',
        role: { value: 'button' },
        name: { value: 'Submit' },
        backendDOMNodeId: 102,
      },
    ]

    const raw = buildUnifiedTreeFromCdp(cdpNodes)
    const filtered = transformTree(raw, { interactive: true, compact: true })
    expect(filtered.role).toBe('document')
    expect(filtered.children?.map((c) => c.role)).toEqual(['textbox', 'button'])

    const updated = {
      ...filtered,
      children: [filtered.children![0]!, { ...filtered.children![1]!, name: 'Submitting...' }],
    }
    const diff = transformTree(updated, { diff: true }, filtered)
    expect(diff.children).toHaveLength(1)
    expect(diff.children![0]!.name).toBe('Submitting...')
    expect(diff.children![0]!.diff).toBe('changed')
  })

  it('synthesizes JS dialog modal nodes', () => {
    const modal = buildJsDialogModal(
      { id: 'dlg-1', type: 'confirm', message: 'Leave page?' },
      's009',
    )
    expect(modal.role).toBe('dialog')
    expect(modal.children?.map((c) => c.ref)).toEqual(['@s009:d_cancel', '@s009:d_ok'])
  })
})

describe('BrowserAxScope & UnifiedControlPlane', () => {
  it('routes cross-surface refs and handles JS dialog blocking', async () => {
    const cdpCalls: Array<{ tabId: number; method: string; params?: Record<string, unknown> }> = []
    const cmdCalls: Array<{ type: string; [k: string]: unknown }> = []
    let activeDialog: { id: string; type: string; message: string } | undefined

    const bridge: BrowserBridgeLike = {
      async getTabs() {
        return [{ id: 42, title: 'GitHub', url: 'https://github.com/login', active: true }]
      },
      async executeCdp<T>(tabId: number, method: string, params?: Record<string, unknown>) {
        cdpCalls.push({ tabId, method, params })
        if (method === 'Page.getFrameTree') {
          return { frameTree: { frame: { id: 'f1', loaderId: 'l1' } } } as T
        }
        if (method === 'Accessibility.getFullAXTree') {
          return {
            nodes: [
              { nodeId: '1', role: { value: 'RootWebArea' }, childIds: ['2', '3'] },
              {
                nodeId: '2',
                parentId: '1',
                role: { value: 'TextField' },
                name: { value: 'Username' },
                backendDOMNodeId: 201,
              },
              {
                nodeId: '3',
                parentId: '1',
                role: { value: 'button' },
                name: { value: 'Sign in' },
                backendDOMNodeId: 202,
              },
            ],
          } as T
        }
        if (method === 'DOM.resolveNode') {
          return { object: { objectId: 'obj-201' } } as T
        }
        if (method === 'DOM.getContentQuads') {
          return { quads: [[10, 20, 110, 20, 110, 60, 10, 60]] } as T
        }
        return {} as T
      },
      async sendCommand(cmd) {
        cmdCalls.push(cmd)
        if (cmd.type === 'get_tab') {
          return { id: '42', title: 'GitHub', url: 'https://github.com/login' }
        }
        if (cmd.type === 'tab_get_js_dialog') {
          return { dialog: activeDialog }
        }
        if (cmd.type === 'tab_handle_js_dialog') {
          activeDialog = undefined
          return {}
        }
        return {}
      },
    }

    const desktopMock = {
      list_windows: async () => [
        {
          id: 3,
          app: 'code',
          title: 'VS Code',
          width: 1200,
          height: 800,
          focused: true,
          modal: false,
        },
      ],
    } as unknown as FullDesktopComputerUseClient

    const plane = new UnifiedControlPlane({ desktop: desktopMock, browser: bridge })
    const surfaces = await plane.surfaces()
    expect(surfaces.map((s) => s.id)).toEqual(['win:3', 'tab:42'])

    const scope = plane.scopeFor('tab:42') as BrowserAxScope
    const snap = await scope.snapshot({ interactive: true })
    expect(snap.to_string()).toContain('surface=tab:42')
    expect(snap.to_string()).toContain('textbox "Username"')

    const inputRef = snap.tree.children![0]!.ref!
    const btnRef = snap.tree.children![1]!.ref!

    // Infer surface purely from @snap:id!
    await plane.scopeFor(inputRef).fill(inputRef, 'nakasyou')
    expect(cdpCalls.some((c) => c.method === 'Runtime.callFunctionOn')).toBe(true)

    // Simulate active JS dialog blocking page elements
    activeDialog = { id: 'dlg-9', type: 'confirm', message: 'Proceed?' }
    await expect(plane.scopeFor(btnRef).click(btnRef)).rejects.toThrowError(/dialog/i)

    // Handle dialog via scope
    await scope.handleDialog('accept')
    expect(cmdCalls.some((c) => c.type === 'tab_handle_js_dialog' && c.action === 'accept')).toBe(
      true,
    )
  })

  it('parses CLI flags cleanly', () => {
    const parsed = parseCliArgs(['-t', 'tab:42', '-i', '-q', 'Submit', '--skeleton', '3', '--diff'])
    expect(parsed.target).toBe('tab:42')
    expect(parsed.interactive).toBe(true)
    expect(parsed.query).toBe('Submit')
    expect(parsed.skeleton).toBe(3)
    expect(parsed.diff).toBe(true)

    const desktopParsed = parseCliArgs(['-t', 'win:1', '--deep', '--synthetic'])
    expect(desktopParsed.target).toBe('win:1')
    expect(desktopParsed.deep).toBe(true)
    expect(desktopParsed.synthetic).toBe(true)
  })

  it('routes sky get_window_state and element actions through AT-SPI daemon RPC when supported', async () => {
    const rpcCalls: Array<{ method: string; params: Record<string, unknown> | undefined }> = []
    const base = fakeTransport()
    const transport = {
      ...base,
      async request<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T> {
        rpcCalls.push({ method, params })
        if (method === 'ax/snapshot') {
          return {
            envelope: {
              surface: { id: 'win:1000010', kind: 'window', backend: 'at_spi' },
              tree: {
                ref: '@s1:1',
                role: 'window',
                name: 'Chromium',
                children: [
                  {
                    ref: '@s1:2',
                    role: 'push_button',
                    name: 'Reload',
                    nativeId: 'atspi::1.55|/btn',
                    states: ['enabled', 'visible', 'showing'],
                    actions: ['click'],
                    subsurface: 'tab:42',
                    children: [],
                  },
                ],
              },
            },
          } as T
        }
        return { ok: true, settled: true, backend_used: 'ax_semantic' } as T
      },
    }

    const { client } = makeClient({ transport })
    const window: Window = {
      id: windowId(1, 10),
      app: 'foot',
      title: 'term',
      width: 0,
      height: 0,
      focused: true,
      modal: false,
    }

    const state = await client.get_window_state({
      window,
      include_screenshot: false,
      deep: true,
    })
    expect(state.ax_tree_source).toBe('at_spi')
    expect(state.ax_tree.children).toHaveLength(1)
    const child = state.ax_tree.children[0]! as typeof state.ax_tree & { subsurface?: string }
    expect(child.id).toBe('@s1:2')
    expect(child.native_id).toBe('atspi::1.55|/btn')
    expect(child.subsurface).toBe('tab:42')
    expect(state.ax_tree.to_string()).toContain('push_button "Reload" [id=@s1:2]')

    await client.perform_secondary_action({
      window,
      element_id: 'atspi::1.55|/btn',
      action: 'click',
    })
    await client.click({
      window,
      element_id: '@s1:2',
      mouse_button: 'left',
      click_count: 1,
    })
    await client.type_text({
      window,
      element_id: '@s1:3',
      text: 'hello',
    })
    await client.scroll({
      window,
      element_id: '@s1:4',
      direction: 'd',
      pixels: 120,
    })

    expect(rpcCalls).toEqual([
      {
        method: 'ax/snapshot',
        params: { surface: 'win:1000010', compact: false, deep: true },
      },
      {
        method: 'ax/action',
        params: { surface: 'win:1000010', target: 'atspi::1.55|/btn', action: 'click' },
      },
      {
        method: 'ax/click',
        params: { surface: 'win:1000010', target: '@s1:2', button: 'left', count: 1 },
      },
      {
        method: 'ax/type',
        params: { surface: 'win:1000010', target: '@s1:3', text: 'hello' },
      },
      {
        method: 'ax/scroll',
        params: { surface: 'win:1000010', target: '@s1:4', direction: 'down', px: 120 },
      },
    ])
  })

  it('supports network capture and console inspection on BrowserAxScope, ConnectBrowserBridge, and CLI flags', async () => {
    const rpcCalls: Array<{ method: string; params: Record<string, unknown> | undefined }> = []
    const fakeClient = {
      request: async <T>(method: string, params?: Record<string, unknown>): Promise<T> => {
        rpcCalls.push({ method, params })
        const bMethod = params?.method
        if (method === 'browser/request' && bMethod === 'startNetworkCapture') {
          return { tabId: 42 } as T
        }
        if (method === 'browser/request' && bMethod === 'searchNetworkRequests') {
          return {
            requests: [
              {
                id: 'r1',
                url: 'https://api.example.test/v1/items',
                method: 'POST',
                status: 201,
                startedDateTime: '2026-11-29T00:00:00Z',
                time: 12,
              },
            ],
            total: 1,
            nextOffset: null,
            recording: true,
            droppedEntries: 0,
          } as T
        }
        if (method === 'browser/request' && bMethod === 'getNetworkRequest') {
          return { _id: 'r1', response: { status: 201 } } as T
        }
        if (method === 'browser/request' && bMethod === 'stopNetworkCapture') {
          return {
            log: { version: '1.2', creator: { name: 'Wayluse', version: '0.1.0' }, entries: [] },
          } as T
        }
        if (method === 'browser/command') {
          const cmd = params?.command as Record<string, unknown>
          if (cmd?.clear) return { logs: [], total: 0, cleared: true } as T
          return {
            logs: [{ level: 'error', source: 'exception', text: 'Uncaught boom', timestamp: 1 }],
            total: 1,
          } as T
        }
        return {} as T
      },
    } as unknown as WayluseClient

    const bridge = new ConnectBrowserBridge(fakeClient)
    const plane = new UnifiedControlPlane({ browser: bridge })
    const tab = plane.tab(42)

    expect(await tab.startNetworkCapture()).toEqual({ tabId: 42 })
    const list = await tab.networkRequests({ method: 'POST', status: 201, query: 'items' })
    expect(list.total).toBe(1)
    expect(list.requests[0]?.id).toBe('r1')
    expect(await tab.networkRequest('r1')).toMatchObject({ _id: 'r1' })
    expect((await tab.stopNetworkCapture()).log.version).toBe('1.2')

    const logs = await tab.consoleLogs({ levels: ['error'], filter: 'boom', limit: 10 })
    expect(logs.total).toBe(1)
    expect(logs.logs[0]?.text).toBe('Uncaught boom')
    expect((await tab.clearConsoleLogs()).cleared).toBe(true)

    expect(rpcCalls).toEqual([
      {
        method: 'browser/request',
        params: { method: 'startNetworkCapture', params: { tabId: 42 }, includeSession: false },
      },
      {
        method: 'browser/request',
        params: {
          method: 'searchNetworkRequests',
          params: { tabId: 42, method: 'POST', status: 201, query: 'items' },
          includeSession: false,
        },
      },
      {
        method: 'browser/request',
        params: {
          method: 'getNetworkRequest',
          params: { tabId: 42, id: 'r1' },
          includeSession: false,
        },
      },
      {
        method: 'browser/request',
        params: { method: 'stopNetworkCapture', params: { tabId: 42 }, includeSession: false },
      },
      {
        method: 'browser/command',
        params: {
          command: {
            type: 'tab_dev_logs',
            browser_id: 'default',
            tab_id: '42',
            levels: ['error'],
            filter: 'boom',
            limit: 10,
          },
        },
      },
      {
        method: 'browser/command',
        params: {
          command: {
            type: 'tab_dev_logs',
            browser_id: 'default',
            tab_id: '42',
            clear: true,
          },
        },
      },
    ])

    const netFlags = parseCliArgs([
      '-t',
      'tab:42',
      '--method',
      'POST',
      '--status',
      '200',
      '--limit',
      '20',
      '--offset',
      '5',
      '--level',
      'error,warn',
      '--clear',
      '--capture-network',
    ])
    expect(netFlags.target).toBe('tab:42')
    expect(netFlags.method).toBe('POST')
    expect(netFlags.status).toBe(200)
    expect(netFlags.limit).toBe(20)
    expect(netFlags.offset).toBe(5)
    expect(netFlags.levels).toEqual(['error', 'warn'])
    expect(netFlags.clear).toBe(true)
    expect(netFlags.captureNetwork).toBe(true)
  })
})
