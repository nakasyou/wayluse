import { afterEach, describe, expect, it, vi } from 'vite-plus/test'
import { CdpManager } from '../src/cdp.ts'
import { CommandExecutor } from '../src/commands.ts'
import type { CursorOverlay } from '../src/cursor-overlay.ts'

afterEach(() => vi.unstubAllGlobals())

describe('extension tab_ax_get_state & tab_ax_action', () => {
  it('indexes AX nodes by backendDOMNodeId and dispatches click/set_value/press_key', async () => {
    ;(globalThis as unknown as { chrome: unknown }).chrome = {
      debugger: { onEvent: { addListener: () => {} } },
    }

    const calls: Array<{ method: string; params: Record<string, unknown> }> = []
    const cdp = {
      async sendCommand(tabId: number, method: string, params: Record<string, unknown> = {}) {
        calls.push({ method, params: { tabId, ...params } })
        if (method === 'Accessibility.getFullAXTree') {
          return {
            nodes: [
              { nodeId: '1', role: { value: 'RootWebArea' }, ignored: false },
              { nodeId: '2', role: { value: 'TextField' }, backendDOMNodeId: 77, ignored: false },
              { nodeId: '3', role: { value: 'button' }, backendDOMNodeId: 88, ignored: false },
            ],
          }
        }
        if (method === 'Page.getFrameTree') {
          return { frameTree: { frame: { id: 'f1', loaderId: 'l1' } } }
        }
        if (method === 'DOM.getContentQuads') {
          return { quads: [[0, 0, 100, 0, 100, 40, 0, 40]] }
        }
        if (method === 'DOM.resolveNode') {
          return { object: { objectId: 'obj-77' } }
        }
        return {}
      },
    } as unknown as CdpManager

    const cursor = {
      async setState() {
        return true
      },
      createArrivalWaiter() {
        return { promise: Promise.resolve(), cancel() {} }
      },
    } as unknown as CursorOverlay

    const executor = new CommandExecutor(cdp, cursor)

    const state = (await executor.execute({
      type: 'tab_ax_get_state',
      browser_id: 'default',
      tab_id: '5',
      content: 'axState',
    })) as { state: string; snapshotId: string; documentKey: string }

    expect(state.documentKey).toBe('f1:l1')
    expect(state.snapshotId).toMatch(/^ax-5-/)

    await executor.execute({
      type: 'tab_ax_action',
      browser_id: 'default',
      tab_id: '5',
      action: { kind: 'set_value', element_index: 0, value: 'hello' },
    })
    expect(calls.some((c) => c.method === 'Runtime.callFunctionOn')).toBe(true)

    await executor.execute({
      type: 'tab_ax_action',
      browser_id: 'default',
      tab_id: '5',
      action: { kind: 'click', target: 1 },
    })
    expect(
      calls.some(
        (c) => c.method === 'Input.dispatchMouseEvent' && c.params['type'] === 'mousePressed',
      ),
    ).toBe(true)
  })

  it('captures console, log, and exception events and supports filtering and clearing', async () => {
    const listeners: Array<(source: { tabId?: number }, method: string, params?: unknown) => void> =
      []
    const sendCalls: Array<{ tabId?: number; method: string }> = []
    vi.stubGlobal('chrome', {
      debugger: {
        attach: vi.fn(async () => {}),
        detach: vi.fn(async () => {}),
        sendCommand: vi.fn(async (target: { tabId?: number }, method: string) => {
          sendCalls.push({ tabId: target.tabId, method })
          return {}
        }),
        onEvent: {
          addListener: (
            fn: (source: { tabId?: number }, method: string, params?: unknown) => void,
          ) => listeners.push(fn),
        },
        onDetach: { addListener: () => {} },
      },
      tabs: { onRemoved: { addListener: () => {} } },
    })

    const cdp = new CdpManager(() => {})
    const cursor = {
      async setState() {
        return true
      },
      createArrivalWaiter() {
        return { promise: Promise.resolve(), cancel() {} }
      },
    } as unknown as CursorOverlay
    const executor = new CommandExecutor(cdp, cursor)

    await cdp.attach(5)
    expect(sendCalls.some((c) => c.tabId === 5 && c.method === 'Runtime.enable')).toBe(true)
    expect(sendCalls.some((c) => c.tabId === 5 && c.method === 'Log.enable')).toBe(true)

    for (const emit of listeners) {
      emit({ tabId: 5 }, 'Runtime.consoleAPICalled', {
        type: 'warning',
        args: [{ value: 'Deprecated API' }],
        stackTrace: { callFrames: [{ url: 'https://example.test/app.js', lineNumber: 12 }] },
      })
      emit({ tabId: 5 }, 'Log.entryAdded', {
        entry: {
          level: 'error',
          text: 'Failed to load resource: 404',
          url: 'https://example.test/img.png',
          lineNumber: 0,
        },
      })
      emit({ tabId: 5 }, 'Runtime.exceptionThrown', {
        exceptionDetails: {
          text: 'Uncaught TypeError',
          url: 'https://example.test/main.js',
          lineNumber: 42,
          exception: { description: 'TypeError: boom' },
          stackTrace: {
            callFrames: [
              {
                functionName: 'run',
                url: 'https://example.test/main.js',
                lineNumber: 42,
                columnNumber: 7,
              },
            ],
          },
        },
      })
    }

    const warned = (await executor.execute({
      type: 'tab_dev_logs',
      browser_id: 'default',
      tab_id: '5',
      levels: ['warn'],
    })) as { logs: Array<Record<string, unknown>>; total: number }
    expect(warned.total).toBe(1)
    expect(warned.logs[0]).toMatchObject({
      level: 'warning',
      source: 'console',
      text: 'Deprecated API',
      url: 'https://example.test/app.js',
      lineNumber: 12,
    })

    const exOnly = (await executor.execute({
      type: 'tab_dev_logs',
      browser_id: 'default',
      tab_id: '5',
      levels: ['error'],
      filter: 'boom',
      limit: 1,
    })) as { logs: Array<Record<string, unknown>>; total: number }
    expect(exOnly.total).toBe(1)
    expect(exOnly.logs[0]).toMatchObject({
      level: 'error',
      source: 'exception',
      text: 'TypeError: boom',
    })
    expect(String(exOnly.logs[0]?.stackTrace)).toContain('run (https://example.test/main.js:42:7)')

    const cleared = (await executor.execute({
      type: 'tab_dev_logs',
      browser_id: 'default',
      tab_id: '5',
      clear: true,
    })) as { logs: Array<Record<string, unknown>>; total: number; cleared: boolean }
    expect(cleared).toEqual({ logs: [], total: 0, cleared: true })
  })
})
