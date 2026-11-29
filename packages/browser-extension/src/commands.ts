/**
 * CommandExecutor — the extension-side dispatch for the 94-command agent
 * vocabulary ({type, browser_id, tab_id, ...}), mirroring the Np() dispatch in
 * the ChatGPT extension. Unknown commands fail with
 * `extension does not support command "<type>".`
 */
import type { Command, CommandType } from './protocol/index.ts'
import type { CdpManager } from './cdp.ts'
import type { CursorOverlay } from './cursor-overlay.ts'

function mods(keys?: string[]): number {
  let bits = 0
  for (const key of keys ?? []) {
    const k = key.toLowerCase()
    bits |=
      k === 'ctrl' || k === 'control'
        ? 2
        : k === 'cmd' || k === 'command' || k === 'meta'
          ? 4
          : k === 'alt' || k === 'option'
            ? 1
            : k === 'shift'
              ? 8
              : 0
  }
  return bits
}

function tabIdOf(command: { tab_id?: string }): number {
  const n = Number(command.tab_id)
  if (!Number.isSafeInteger(n)) throw new Error(`Invalid tab_id: ${command.tab_id}`)
  return n
}

interface LogEntry {
  level: string
  source?: 'console' | 'log' | 'exception'
  text: string
  timestamp: number
  url?: string
  lineNumber?: number
  stackTrace?: string
}

export class CommandExecutor {
  private devLogs = new Map<number, LogEntry[]>()
  private dialogs = new Map<
    number,
    { id: string; type: string; message?: string; defaultPrompt?: string }
  >()
  private axIndexMaps = new Map<
    number,
    { snapshotId: string; docKey: string; indexMap: Map<number, number> }
  >()
  private nextMoveSequence = 1

  constructor(
    private cdp: CdpManager,
    private cursor: CursorOverlay,
  ) {
    chrome.debugger.onEvent.addListener((source, method, params) => {
      const tabId = source.tabId
      if (tabId == null) return
      if (method === 'Runtime.consoleAPICalled') {
        const p = (params ?? {}) as {
          type?: string
          args?: Array<{ value?: unknown; description?: string }>
          stackTrace?: { callFrames?: Array<{ url?: string; lineNumber?: number }> }
        }
        const topFrame = p.stackTrace?.callFrames?.[0]
        const text =
          p.args
            ?.map((a) =>
              typeof a.value === 'string'
                ? a.value
                : a.value !== undefined
                  ? JSON.stringify(a.value)
                  : (a.description ?? ''),
            )
            .join(' ') ?? ''
        this.pushDevLog(tabId, {
          level: p.type ?? 'log',
          source: 'console',
          text,
          timestamp: Date.now(),
          ...(topFrame?.url ? { url: topFrame.url } : {}),
          ...(topFrame?.lineNumber !== undefined ? { lineNumber: topFrame.lineNumber } : {}),
        })
      }
      if (method === 'Log.entryAdded') {
        const p = (params ?? {}) as {
          entry?: { level?: string; text?: string; url?: string; lineNumber?: number }
        }
        this.pushDevLog(tabId, {
          level: p.entry?.level ?? 'log',
          source: 'log',
          text: p.entry?.text ?? '',
          timestamp: Date.now(),
          ...(p.entry?.url ? { url: p.entry.url } : {}),
          ...(p.entry?.lineNumber !== undefined ? { lineNumber: p.entry.lineNumber } : {}),
        })
      }
      if (method === 'Runtime.exceptionThrown') {
        const p = (params ?? {}) as {
          exceptionDetails?: {
            text?: string
            url?: string
            lineNumber?: number
            exception?: { description?: string; value?: unknown }
            stackTrace?: {
              callFrames?: Array<{
                functionName?: string
                url?: string
                lineNumber?: number
                columnNumber?: number
              }>
            }
          }
        }
        const details = p.exceptionDetails
        const exText =
          details?.exception?.description ??
          (typeof details?.exception?.value === 'string' ? details.exception.value : undefined) ??
          details?.text ??
          'Uncaught exception'
        const frames = details?.stackTrace?.callFrames
          ?.map(
            (f) =>
              `at ${f.functionName || '(anonymous)'} (${f.url ?? '<unknown>'}:${f.lineNumber ?? 0}:${f.columnNumber ?? 0})`,
          )
          .join('\n')
        this.pushDevLog(tabId, {
          level: 'error',
          source: 'exception',
          text: exText,
          timestamp: Date.now(),
          ...(details?.url ? { url: details.url } : {}),
          ...(details?.lineNumber !== undefined ? { lineNumber: details.lineNumber } : {}),
          ...(frames ? { stackTrace: frames } : {}),
        })
      }
      if (method === 'Page.javascriptDialogOpening') {
        const p = params as { type?: string; message?: string; defaultPrompt?: string }
        this.dialogs.set(tabId, {
          id: `dialog-${tabId}-${Date.now()}`,
          type: p.type ?? 'alert',
          message: p.message,
          defaultPrompt: p.defaultPrompt,
        })
      }
      if (method === 'Page.javascriptDialogClosed') this.dialogs.delete(tabId)
    })
    chrome.tabs?.onRemoved?.addListener((tabId) => {
      this.devLogs.delete(tabId)
      this.dialogs.delete(tabId)
      this.axIndexMaps.delete(tabId)
    })
  }

  private pushDevLog(tabId: number, entry: LogEntry): void {
    const list = this.devLogs.get(tabId) ?? []
    list.push(entry)
    if (list.length > 1000) list.shift()
    this.devLogs.set(tabId, list)
  }

  async execute<T extends CommandType>(command: Command<T>): Promise<unknown> {
    const type = command.type
    const tabId = 'tab_id' in command ? tabIdOf(command as { tab_id?: string }) : undefined
    const c = command as Record<string, unknown>
    const sess = {
      sessionId: typeof c['session_id'] === 'string' ? (c['session_id'] as string) : null,
      turnId: typeof c['turn_id'] === 'string' ? (c['turn_id'] as string) : null,
    }

    switch (type) {
      // ---- tabs ----
      case 'create_tab': {
        const tab = await chrome.tabs.create({ url: 'about:blank', active: false })
        return { id: String(tab.id) }
      }
      case 'close_tab': {
        await chrome.tabs.remove(tabId!)
        return {}
      }
      case 'get_tab': {
        const tab = await chrome.tabs.get(tabId!)
        return { id: String(tab.id), title: tab.title, url: tab.url }
      }
      case 'list_tabs': {
        const tabs = await chrome.tabs.query({})
        return {
          tabs: tabs.map((t) => ({ id: String(t.id), url: t.url, title: t.title })),
        }
      }
      case 'selected_tab': {
        const [tab] = await chrome.tabs.query({ active: true, currentWindow: true })
        return { id: tab?.id == null ? undefined : String(tab.id) }
      }
      case 'mark_tab':
        return {}
      case 'name_session':
        return {}
      case 'navigate_tab_url': {
        await chrome.tabs.update(tabId!, { url: String(c['url']) })
        return {}
      }
      case 'navigate_tab_back':
      case 'navigate_tab_forward':
      case 'navigate_tab_reload': {
        const expr =
          type === 'navigate_tab_back'
            ? 'history.back()'
            : type === 'navigate_tab_forward'
              ? 'history.forward()'
              : 'location.reload()'
        await this.evaluate(tabId!, expr)
        return {}
      }
      case 'tab_manual_handoff_request':
        return {}

      // ---- browsers ----
      case 'list_browsers':
      case 'get_browser':
      case 'get_default_browser':
      case 'get_browser_for_url': {
        const browser = {
          id: `wayluse-${chrome.runtime.id}`,
          name: 'wayluse Browser Bridge',
          type: 'extension',
          family: 'chromium',
        }
        return type === 'list_browsers' ? [browser] : browser
      }
      case 'get_browser_documentation':
      case 'get_documentation':
        return { markdown: '' }
      case 'runtime_config':
        return {}

      // ---- computer use ----
      case 'cua_click':
      case 'cua_double_click': {
        const button = c['button'] === 1 ? 'middle' : c['button'] === 2 ? 'right' : 'left'
        const clickCount = type === 'cua_double_click' ? 2 : 1
        await this.pointerTo(tabId!, Number(c['x']), Number(c['y']), sess)
        const base = {
          x: Number(c['x']),
          y: Number(c['y']),
          button,
          clickCount,
          modifiers: mods(c['keys'] as string[]),
        }
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mousePressed',
          ...base,
        })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseReleased',
          ...base,
        })
        return {}
      }
      case 'cua_move': {
        await this.pointerTo(tabId!, Number(c['x']), Number(c['y']), sess)
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseMoved',
          x: Number(c['x']),
          y: Number(c['y']),
        })
        return {}
      }
      case 'cua_drag': {
        const path = (c['path'] as Array<{ x: number; y: number }>) ?? []
        if (path.length === 0) return {}
        const first = path[0]!
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseMoved',
          x: first.x,
          y: first.y,
        })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mousePressed',
          x: first.x,
          y: first.y,
          button: 'left',
          clickCount: 1,
        })
        for (const point of path.slice(1)) {
          await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
            type: 'mouseMoved',
            x: point.x,
            y: point.y,
            button: 'left',
          })
        }
        const last = path[path.length - 1]!
        void this.pointerTo(tabId!, last.x, last.y, { ...sess, waitForArrival: false })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseReleased',
          x: last.x,
          y: last.y,
          button: 'left',
          clickCount: 1,
        })
        return {}
      }
      case 'cua_scroll': {
        await this.pointerTo(tabId!, Number(c['x']), Number(c['y']), sess)
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseWheel',
          x: Number(c['x']),
          y: Number(c['y']),
          deltaX: Number(c['scroll_x'] ?? 0),
          deltaY: Number(c['scroll_y'] ?? 0),
        })
        return {}
      }
      case 'cua_type': {
        await this.cdp.sendCommand(tabId!, 'Input.insertText', { text: String(c['text']) })
        return {}
      }
      case 'cua_keypress': {
        const keys = (c['keys'] as string[]) ?? []
        const key = keys[keys.length - 1] ?? ''
        const event = keyEvent(key, mods(keys.slice(0, -1)))
        await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyDown', ...event })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyUp', ...event })
        return {}
      }
      case 'cua_download_media':
      case 'dom_cua_download_media':
      case 'playwright_locator_download_media': {
        const url = await this.evaluate<string>(
          tabId!,
          c['selector'] != null
            ? `document.querySelector(${JSON.stringify(c['selector'])})?.currentSrc ?? document.querySelector(${JSON.stringify(c['selector'])})?.src`
            : 'document.elementFromPoint(0,0)?.src',
        )
        if (url == null) throw new Error('No media found')
        const downloadId = await chrome.downloads.download({ url: String(url) })
        return { path: `download:${downloadId}` }
      }

      // ---- dom computer use (node_id resolves via DOM domain) ----
      case 'dom_cua_click':
      case 'dom_cua_double_click': {
        const { x, y } = await this.nodeCenter(tabId!, Number(c['node_id']))
        await this.pointerTo(tabId!, x, y, sess)
        const clickCount = type === 'dom_cua_double_click' ? 2 : 1
        const base = { x, y, button: 'left', clickCount }
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mousePressed',
          ...base,
        })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
          type: 'mouseReleased',
          ...base,
        })
        return {}
      }
      case 'dom_cua_type': {
        await this.cdp.sendCommand(tabId!, 'Input.insertText', { text: String(c['text']) })
        return {}
      }
      case 'dom_cua_keypress': {
        const keys = (c['keys'] as string[]) ?? []
        const event = keyEvent(keys[keys.length - 1] ?? '', mods(keys.slice(0, -1)))
        await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyDown', ...event })
        await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyUp', ...event })
        return {}
      }
      case 'dom_cua_scroll': {
        if (c['node_id'] != null) {
          const { x, y } = await this.nodeCenter(tabId!, Number(c['node_id']))
          await this.pointerTo(tabId!, x, y, sess)
          await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
            type: 'mouseWheel',
            x,
            y,
            deltaX: Number(c['scroll_x'] ?? 0),
            deltaY: Number(c['scroll_y'] ?? 0),
          })
        } else {
          await this.evaluate(
            tabId!,
            `window.scrollBy(${Number(c['scroll_x'] ?? 0)}, ${Number(c['scroll_y'] ?? 0)})`,
          )
        }
        return {}
      }
      case 'dom_cua_get_visible_dom': {
        const dom = await this.evaluate<string>(tabId!, 'document.documentElement.outerHTML')
        return { dom: dom ?? '' }
      }

      // ---- playwright ----
      case 'playwright_evaluate': {
        const p = c as { script: string; selector?: string; timeout_ms?: number }
        const expr =
          p.selector != null
            ? `(() => { const el = document.querySelector(${JSON.stringify(p.selector)}); return (${p.script})(el) })()`
            : p.script
        const value = await this.evaluate(tabId!, expr, true)
        return { value }
      }
      case 'playwright_dom_snapshot': {
        const snapshot = await this.evaluate<string>(tabId!, 'document.documentElement.outerHTML')
        return { snapshot: snapshot ?? '' }
      }
      case 'playwright_element_info': {
        const value = await this.evaluate<unknown>(
          tabId!,
          `(() => { const el = document.elementFromPoint(${Number(c['x'])}, ${Number(c['y'])}); return el ? { tag: el.tagName, rect: el.getBoundingClientRect().toJSON(), text: el.textContent?.slice(0,200) } : null })()`,
          true,
        )
        return { elements: value == null ? [] : [value] }
      }
      case 'playwright_element_screenshot':
      case 'tab_screenshot': {
        const params: Record<string, unknown> = { format: 'png' }
        if (c['fullPage']) params.captureBeyondViewport = true
        const clipFields = ['cropX', 'cropY', 'cropWidth', 'cropHeight'] as const
        if (clipFields.some((f) => c[f] != null)) {
          params.clip = {
            x: Number(c['cropX'] ?? 0),
            y: Number(c['cropY'] ?? 0),
            width: Number(c['cropWidth'] ?? 1),
            height: Number(c['cropHeight'] ?? 1),
            scale: 1,
          }
        }
        const result = (await this.cdp.sendCommand(tabId!, 'Page.captureScreenshot', params)) as {
          data: string
        }
        return { data: result.data }
      }
      case 'playwright_wait_for_url': {
        const deadline = Date.now() + Number(c['timeout_ms'] ?? 30_000)
        const wanted = String(c['url'])
        for (;;) {
          const tab = await chrome.tabs.get(tabId!)
          if (tab.url === wanted || tab.url?.startsWith(wanted)) return {}
          if (Date.now() > deadline) throw new Error('Timed out waiting for URL')
          await sleep(100)
        }
      }
      case 'playwright_wait_for_load_state': {
        const state = (c['state'] as string | undefined) ?? 'load'
        if (state === 'load') {
          const deadline = Date.now() + Number(c['timeout_ms'] ?? 30_000)
          for (;;) {
            const tab = await chrome.tabs.get(tabId!)
            if (tab.status === 'complete') return {}
            if (Date.now() > deadline) throw new Error('Timed out waiting for load')
            await sleep(100)
          }
        }
        return {}
      }
      case 'playwright_wait_for_timeout': {
        await sleep(Number(c['timeout_ms'] ?? 0))
        return {}
      }
      case 'playwright_wait_for_download':
      case 'playwright_download_path': {
        const downloadId = await new Promise<number>((resolve, reject) => {
          const timer = setTimeout(
            () => reject(new Error('Timed out waiting for download')),
            Number(c['timeout_ms'] ?? 30_000),
          )
          const listener = (item: chrome.downloads.DownloadItem): void => {
            clearTimeout(timer)
            chrome.downloads.onCreated.removeListener(listener)
            resolve(item.id)
          }
          chrome.downloads.onCreated.addListener(listener)
        })
        return type === 'playwright_wait_for_download'
          ? { download_id: String(downloadId) }
          : { path: `download:${downloadId}` }
      }
      case 'playwright_wait_for_file_chooser':
        throw new Error('File chooser interception is not supported')
      case 'playwright_file_chooser_set_files':
        throw new Error('File chooser interception is not supported')
      case 'playwright_locator_click':
      case 'playwright_locator_dblclick': {
        const sel = String(c['selector'])
        const clickCount = type === 'playwright_locator_dblclick' ? 2 : 1
        const base = {
          clickCount,
          modifiers: mods(c['modifiers'] as string[]),
          button: (c['button'] as string | undefined) ?? 'left',
        }
        const expr = `(() => {
          const el = document.querySelector(${JSON.stringify(sel)});
          if (!el) throw new Error('locator resolved to no element');
          const r = el.getBoundingClientRect();
          const cx = r.left + r.width/2, cy = r.top + r.height/2;
          const opts = { bubbles: true, cancelable: true, view: window, detail: ${clickCount}, clientX: cx, clientY: cy };
          el.dispatchEvent(new MouseEvent('mousedown', opts));
          el.dispatchEvent(new MouseEvent('mouseup', opts));
          el.dispatchEvent(new MouseEvent('click', opts));
          return true;
        })()`
        void base
        await this.evaluate(tabId!, expr)
        return {}
      }
      case 'playwright_locator_fill': {
        const expr = `(() => {
          const el = document.querySelector(${JSON.stringify(String(c['selector']))});
          if (!el) throw new Error('locator resolved to no element');
          el.focus();
          el.value = ${JSON.stringify(String(c['value']))};
          el.dispatchEvent(new Event('input', { bubbles: true }));
          el.dispatchEvent(new Event('change', { bubbles: true }));
          return true;
        })()`
        await this.evaluate(tabId!, expr)
        return {}
      }
      case 'playwright_locator_press':
      case 'playwright_locator_press_sequentially': {
        const value = String(c['value'])
        if (type === 'playwright_locator_press_sequentially') {
          await this.evaluate(
            tabId!,
            `document.querySelector(${JSON.stringify(String(c['selector']))})?.focus()`,
          )
          await this.cdp.sendCommand(tabId!, 'Input.insertText', { text: value })
        } else {
          const event = keyEvent(value, 0)
          await this.evaluate(
            tabId!,
            `document.querySelector(${JSON.stringify(String(c['selector']))})?.focus()`,
          )
          await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', {
            type: 'keyDown',
            ...event,
          })
          await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyUp', ...event })
        }
        return {}
      }
      case 'playwright_locator_wait_for': {
        const sel = String(c['selector'])
        const state = String(c['state'])
        const deadline = Date.now() + Number(c['timeout_ms'] ?? 30_000)
        const check =
          state === 'visible' || state === 'attached'
            ? `!!document.querySelector(${JSON.stringify(sel)})`
            : `!document.querySelector(${JSON.stringify(sel)})`
        for (;;) {
          if (await this.evaluate<boolean>(tabId!, check)) return {}
          if (Date.now() > deadline) throw new Error('Timed out waiting for locator state')
          await sleep(100)
        }
      }
      case 'playwright_locator_count': {
        const count = await this.evaluate<number>(
          tabId!,
          `document.querySelectorAll(${JSON.stringify(String(c['selector']))}).length`,
        )
        return { count: count ?? 0 }
      }
      case 'playwright_locator_select_option': {
        const values = await this.evaluate<string[]>(
          tabId!,
          `(() => {
            const el = document.querySelector(${JSON.stringify(String(c['selector']))});
            if (!el || el.tagName !== 'SELECT') throw new Error('locator resolved to no select element');
            const sels = ${JSON.stringify(c['selections'])};
            for (const opt of el.options) {
              opt.selected = sels.some(s => typeof s === 'string' ? s === opt.value : (s.value === opt.value || s.label === opt.label || s.index === opt.index));
            }
            el.dispatchEvent(new Event('input', { bubbles: true }));
            el.dispatchEvent(new Event('change', { bubbles: true }));
            return [...el.selectedOptions].map(o => o.value);
          })()`,
          true,
        )
        return { values: values ?? [] }
      }
      case 'playwright_locator_set_checked': {
        await this.evaluate(
          tabId!,
          `(() => {
            const el = document.querySelector(${JSON.stringify(String(c['selector']))});
            if (!el) throw new Error('locator resolved to no element');
            el.checked = ${c['checked'] === true};
            el.dispatchEvent(new Event('input', { bubbles: true }));
            el.dispatchEvent(new Event('change', { bubbles: true }));
            return true;
          })()`,
        )
        return {}
      }
      case 'playwright_locator_is_visible': {
        const visible = await this.evaluate<boolean>(
          tabId!,
          `(() => { const el = document.querySelector(${JSON.stringify(String(c['selector']))}); if (!el) return false; const r = el.getBoundingClientRect(); return r.width > 0 && r.height > 0 })()`,
          true,
        )
        return { visible: visible ?? false }
      }
      case 'playwright_locator_is_enabled': {
        const enabled = await this.evaluate<boolean>(
          tabId!,
          `(() => { const el = document.querySelector(${JSON.stringify(String(c['selector']))}); return el ? !el.disabled : false })()`,
          true,
        )
        return { enabled: enabled ?? false }
      }
      case 'playwright_locator_all_text_contents': {
        const values = await this.evaluate<string[]>(
          tabId!,
          `[...document.querySelectorAll(${JSON.stringify(String(c['selector']))})].map(e => e.textContent)`,
          true,
        )
        return { values: values ?? [] }
      }
      case 'playwright_locator_text_content': {
        const value = await this.evaluate<string | null>(
          tabId!,
          `document.querySelector(${JSON.stringify(String(c['selector']))})?.textContent ?? null`,
          true,
        )
        return { value: value ?? null }
      }
      case 'playwright_locator_inner_text': {
        const value = await this.evaluate<string>(
          tabId!,
          `document.querySelector(${JSON.stringify(String(c['selector']))})?.innerText ?? ''`,
          true,
        )
        return { value: value ?? '' }
      }
      case 'playwright_locator_get_attribute': {
        const value = await this.evaluate<string | null>(
          tabId!,
          `document.querySelector(${JSON.stringify(String(c['selector']))})?.getAttribute(${JSON.stringify(String(c['name']))}) ?? null`,
          true,
        )
        return { value: value ?? null }
      }
      case 'playwright_locator_read_all': {
        const values = await this.evaluate<unknown[]>(
          tabId!,
          `[...document.querySelectorAll(${JSON.stringify(String(c['selector']))})].map(e => e.innerText ?? e.textContent)`,
          true,
        )
        return { values: values ?? [] }
      }

      // ---- accessibility ----
      case 'tab_ax_get_state': {
        const content = (c['content'] as string | undefined) ?? 'axState'
        const wantsScreenshot = content !== 'axState'
        const wantsState = content !== 'screenshot'
        const out: Record<string, unknown> = {}
        if (wantsState) {
          const tree = (await this.cdp
            .sendCommand(tabId!, 'Accessibility.getFullAXTree', {})
            .catch(async () => {
              await this.cdp.sendCommand(tabId!, 'Accessibility.enable', {})
              return this.cdp.sendCommand(tabId!, 'Accessibility.getFullAXTree', {})
            })) as {
            nodes?: Array<{ nodeId?: string; backendDOMNodeId?: number; ignored?: boolean }>
          }
          const ft = (await this.cdp
            .sendCommand(tabId!, 'Page.getFrameTree', {})
            .catch(() => undefined)) as
            | { frameTree?: { frame?: { id?: string; loaderId?: string } } }
            | undefined
          const docKey = ft?.frameTree?.frame
            ? `${ft.frameTree.frame.id ?? ''}:${ft.frameTree.frame.loaderId ?? ''}`
            : `tab-${tabId!}`
          const snapshotId = `ax-${tabId!}-${Date.now().toString(36)}`
          const indexMap = new Map<number, number>()
          let idx = 0
          for (const node of tree.nodes ?? []) {
            if (!node.ignored && node.backendDOMNodeId != null) {
              indexMap.set(idx++, node.backendDOMNodeId)
            }
          }
          this.axIndexMaps.set(tabId!, { snapshotId, docKey, indexMap })
          out['state'] = JSON.stringify(tree)
          out['snapshotId'] = snapshotId
          out['documentKey'] = docKey
        }
        if (wantsScreenshot) {
          const shot = (await this.cdp.sendCommand(tabId!, 'Page.captureScreenshot', {
            format: 'png',
          })) as { data: string }
          out['data'] = shot.data
        }
        return out
      }
      case 'tab_ax_action': {
        const action = c['action'] as {
          kind: string
          node_id?: string
          element_index?: number | null
          target?: number | [number, number]
          from?: [number, number]
          to?: [number, number]
          mouse_button?: string
          click_count?: number
          key?: string
          direction?: string
          pages?: number
          text?: string
          value?: string
        }
        const activeDialog = this.dialogs.get(tabId!)
        if (activeDialog && action.kind !== 'click' && action.kind !== 'press_key') {
          throw new Error(
            `Browser action "${action.kind}" blocked by active JavaScript ${activeDialog.type} dialog`,
          )
        }
        const resolveBackendId = (
          idxOrNodeId: number | string | undefined | null,
        ): number | undefined => {
          if (idxOrNodeId == null) return undefined
          if (typeof idxOrNodeId === 'number') {
            return this.axIndexMaps.get(tabId!)?.indexMap.get(idxOrNodeId) ?? idxOrNodeId
          }
          return Number(idxOrNodeId)
        }
        switch (action.kind) {
          case 'click': {
            let x: number
            let y: number
            if (Array.isArray(action.target)) {
              ;[x, y] = action.target
            } else {
              const id = resolveBackendId(action.target ?? action.node_id)
              if (id == null) throw new Error('click requires target or node_id')
              ;({ x, y } = await this.backendNodeCenter(tabId!, id))
            }
            await this.pointerTo(tabId!, x, y, sess)
            const btn =
              action.mouse_button === 'right' || action.mouse_button === 'r'
                ? 'right'
                : action.mouse_button === 'middle' || action.mouse_button === 'm'
                  ? 'middle'
                  : 'left'
            const count = action.click_count ?? 1
            for (let i = 1; i <= count; i += 1) {
              await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
                type: 'mousePressed',
                x,
                y,
                button: btn,
                clickCount: i,
              })
              await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
                type: 'mouseReleased',
                x,
                y,
                button: btn,
                clickCount: i,
              })
            }
            return {}
          }
          case 'drag': {
            if (!action.from || !action.to) throw new Error('drag requires from and to coordinates')
            const [fx, fy] = action.from
            const [tx, ty] = action.to
            void this.pointerTo(tabId!, fx, fy, { ...sess, waitForArrival: false })
            await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
              type: 'mousePressed',
              x: fx,
              y: fy,
              button: 'left',
              clickCount: 1,
            })
            void this.pointerTo(tabId!, tx, ty, { ...sess, waitForArrival: false })
            await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
              type: 'mouseMoved',
              x: tx,
              y: ty,
            })
            await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
              type: 'mouseReleased',
              x: tx,
              y: ty,
              button: 'left',
              clickCount: 1,
            })
            return {}
          }
          case 'type_text':
          case 'paste': {
            const id = resolveBackendId(action.element_index ?? action.node_id)
            if (id != null) {
              await this.cdp.sendCommand(tabId!, 'DOM.enable', {})
              await this.cdp.sendCommand(tabId!, 'DOM.focus', { backendNodeId: id })
            }
            await this.cdp.sendCommand(tabId!, 'Input.insertText', { text: action.text ?? '' })
            return {}
          }
          case 'set_value': {
            const id = resolveBackendId(action.element_index ?? action.node_id)
            if (id == null) throw new Error('set_value requires element_index or node_id')
            const { object } = (await this.cdp.sendCommand(tabId!, 'DOM.resolveNode', {
              backendNodeId: id,
            })) as { object?: { objectId?: string } }
            if (!object?.objectId) throw new Error(`Unable to resolve node ${id}`)
            await this.cdp.sendCommand(tabId!, 'Runtime.callFunctionOn', {
              objectId: object.objectId,
              functionDeclaration: `function(val) {
                this.focus();
                this.value = val;
                this.dispatchEvent(new Event('input', { bubbles: true }));
                this.dispatchEvent(new Event('change', { bubbles: true }));
              }`,
              arguments: [{ value: action.value ?? '' }],
            })
            return {}
          }
          case 'press_key': {
            const id = resolveBackendId(action.element_index ?? action.node_id)
            if (id != null) {
              await this.cdp.sendCommand(tabId!, 'DOM.enable', {})
              await this.cdp.sendCommand(tabId!, 'DOM.focus', { backendNodeId: id })
            }
            const ev = keyEvent(action.key ?? 'Enter', 0)
            await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyDown', ...ev })
            await this.cdp.sendCommand(tabId!, 'Input.dispatchKeyEvent', { type: 'keyUp', ...ev })
            return {}
          }
          case 'scroll': {
            let x = 400
            let y = 300
            if (Array.isArray(action.target)) {
              ;[x, y] = action.target
            } else if (action.target != null) {
              const id = resolveBackendId(action.target)
              if (id != null) ({ x, y } = await this.backendNodeCenter(tabId!, id))
            }
            const px = Math.round((action.pages ?? 1) * 500)
            const dir = action.direction ?? 'down'
            const deltaX =
              dir === 'left' || dir === 'l' ? -px : dir === 'right' || dir === 'r' ? px : 0
            const deltaY =
              dir === 'up' || dir === 'u' ? -px : dir === 'down' || dir === 'd' ? px : 0
            await this.cdp.sendCommand(tabId!, 'Input.dispatchMouseEvent', {
              type: 'mouseWheel',
              x,
              y,
              deltaX,
              deltaY,
            })
            return {}
          }
          default:
            throw new Error(`Unsupported tab_ax_action kind: ${action.kind}`)
        }
      }

      // ---- cdp ----
      case 'tab_cdp_call': {
        return this.cdp.sendCommand(
          tabId!,
          String(c['method']),
          (c['params'] as Record<string, unknown>) ?? {},
        )
      }
      case 'tab_cdp_events':
        return { events: [] }

      // ---- clipboard ----
      case 'tab_clipboard_read_text': {
        const text = await this.evaluate<string>(tabId!, 'navigator.clipboard.readText()', true)
        return { text: text ?? '' }
      }
      case 'tab_clipboard_write_text': {
        await this.evaluate(
          tabId!,
          `navigator.clipboard.writeText(${JSON.stringify(String(c['text']))})`,
          true,
        )
        return {}
      }
      case 'tab_clipboard_read':
        return { items: [] }
      case 'tab_clipboard_write':
        return {}

      // ---- content ----
      case 'tab_content_export': {
        const [result] = await chrome.scripting.executeScript({
          target: { tabId: tabId! },
          func: () => document.documentElement.innerText,
        })
        return { markdown: result?.result ?? '' }
      }
      case 'tab_content_export_gsuite':
      case 'tab_content_export_youtube_transcript':
        return {}
      case 'tabs_content':
        return { items: [] }

      // ---- dialogs ----
      case 'tab_get_js_dialog': {
        await this.cdp.sendCommand(tabId!, 'Page.enable', {})
        const dialog = this.dialogs.get(tabId!)
        return { dialog }
      }
      case 'tab_handle_js_dialog': {
        await this.cdp.sendCommand(tabId!, 'Page.handleJavaScriptDialog', {
          accept: c['action'] === 'accept',
          promptText: c['prompt_text'],
        })
        this.dialogs.delete(tabId!)
        return {}
      }

      // ---- misc ----
      case 'tab_dev_logs': {
        if (typeof this.cdp.attach === 'function') {
          try {
            await this.cdp.attach(tabId!)
          } catch {}
        }
        if (c['clear'] === true) {
          this.devLogs.delete(tabId!)
          return { logs: [], total: 0, cleared: true }
        }
        const list = this.devLogs.get(tabId!) ?? []
        const filterText =
          typeof c['filter'] === 'string' && c['filter'].length > 0
            ? c['filter'].toLowerCase()
            : undefined
        const rawLevels = Array.isArray(c['levels'])
          ? (c['levels'] as unknown[])
              .filter((v): v is string => typeof v === 'string' && v.trim().length > 0)
              .map((v) => {
                const lower = v.trim().toLowerCase()
                return lower === 'warn' ? 'warning' : lower
              })
          : undefined
        const filtered = list.filter((entry) => {
          if (rawLevels && rawLevels.length > 0) {
            const lvl = entry.level.toLowerCase() === 'warn' ? 'warning' : entry.level.toLowerCase()
            if (!rawLevels.includes(lvl)) return false
          }
          if (filterText !== undefined) {
            const hay =
              `${entry.text}\n${entry.url ?? ''}\n${entry.source ?? ''}\n${entry.stackTrace ?? ''}`.toLowerCase()
            if (!hay.includes(filterText)) return false
          }
          return true
        })
        const limitVal = c['limit'] !== undefined ? Number(c['limit']) : undefined
        const sliced =
          limitVal !== undefined && Number.isFinite(limitVal) && limitVal >= 0
            ? limitVal === 0
              ? []
              : filtered.slice(-Math.floor(limitVal))
            : filtered
        return { logs: sliced, total: filtered.length }
      }
      case 'tab_bot_detection_report':
      case 'tab_browser_auth_handoff':
        return {}
      case 'tab_page_assets_list':
        return { assets: [] }
      case 'tab_page_assets_bundle':
        return {}

      // ---- webmcp ----
      case 'webmcp_list_tools': {
        const tools = await this.evaluate<unknown[]>(
          tabId!,
          `navigator.modelContext?.listTools?.() ?? []`,
          true,
        )
        return { tools: tools ?? [] }
      }
      case 'webmcp_invoke_tool': {
        const result = await this.evaluate(
          tabId!,
          `navigator.modelContext?.invokeTool?.(${JSON.stringify(String(c['tool_name']))}, ${JSON.stringify(c['input'])})`,
          true,
        )
        return { result }
      }

      // ---- browser capabilities ----
      case 'browser_visibility_get': {
        const tab = await chrome.tabs.get(tabId ?? 0).catch(() => undefined)
        const win = tab?.windowId != null ? await chrome.windows.get(tab.windowId) : undefined
        return { visible: win != null && win.state !== 'minimized' }
      }
      case 'browser_visibility_set': {
        const tab = await chrome.tabs.get(tabId ?? 0).catch(() => undefined)
        if (tab?.windowId != null) {
          await chrome.windows.update(tab.windowId, {
            state: c['visible'] === true ? 'normal' : 'minimized',
          })
        }
        return {}
      }
      case 'browser_viewport_set': {
        const tab = await chrome.tabs.get(tabId ?? 0).catch(() => undefined)
        if (tab?.windowId != null) {
          await chrome.windows.update(tab.windowId, {
            width: Number(c['width']),
            height: Number(c['height']),
          })
        }
        return {}
      }
      case 'browser_viewport_reset':
        return {}
      case 'browser_management_call': {
        const namespace = String(c['namespace'])
        const method = String(c['method'])
        const args = (c['args'] as unknown[]) ?? []
        const api = (
          chrome as unknown as Record<string, Record<string, (...a: unknown[]) => unknown>>
        )[namespace]
        const fn = api?.[method]
        if (typeof fn !== 'function')
          throw new Error(`Unknown management call ${namespace}.${method}`)
        const value = await fn.apply(api, args)
        return { value }
      }
      case 'browser_management_get_audit_trail':
        return { changes: [] }
      case 'browser_bootstrap_grant':
      case 'browser_offline':
      case 'browser_side_chat':
      case 'browser_side_chat_prompt_prefill':
      case 'browser_tab_context':
      case 'browser_tab_mentions_invalidated':
        return {}

      default:
        throw new Error(`extension does not support command "${type}".`)
    }
  }

  /**
   * Move the virtual agent pointer to a point. Like the real extension's
   * `ui.moveMouse` inside clickPoint, clicks/scrolls wait for the cursor to
   * land before the input event fires; drags pass waitForArrival: false so the
   * cursor trails the pointer path without blocking each intermediate point.
   */
  private async pointerTo(
    tabId: number,
    x: number,
    y: number,
    opts: { sessionId?: string | null; turnId?: string | null; waitForArrival?: boolean } = {},
  ): Promise<void> {
    const sessionId = opts.sessionId ?? ''
    const turnId = opts.turnId ?? ''
    const moveSequence = opts.waitForArrival === false ? null : this.nextMoveSequence++
    const waiter =
      moveSequence != null
        ? this.cursor.createArrivalWaiter(tabId, moveSequence, sessionId, turnId)
        : null
    let delivered = false
    try {
      delivered = await this.cursor.setState(tabId, {
        cursor: { visible: true, x, y, moveSequence },
        isVisible: true,
        sessionId,
        turnId,
      })
    } catch {}
    if (waiter != null) {
      if (!delivered) {
        waiter.cancel()
      } else {
        try {
          await waiter.promise
        } catch {}
      }
    }
  }

  private async evaluate<T>(
    tabId: number,
    expression: string,
    returnByValue = true,
  ): Promise<T | undefined> {
    const result = (await this.cdp.sendCommand(tabId, 'Runtime.evaluate', {
      expression,
      awaitPromise: true,
      returnByValue,
    })) as { result?: { value?: T }; exceptionDetails?: { exception?: { description?: string } } }
    if (result.exceptionDetails) {
      throw new Error(result.exceptionDetails.exception?.description ?? 'Evaluation failed')
    }
    return result.result?.value
  }

  private async nodeCenter(tabId: number, nodeId: number): Promise<{ x: number; y: number }> {
    await this.cdp.sendCommand(tabId, 'DOM.enable', {})
    const box = (await this.cdp.sendCommand(tabId, 'DOM.getContentQuads', { nodeId })) as {
      quads?: number[][]
    }
    const quad = box.quads?.[0]
    if (!quad || quad.length < 8) throw new Error(`Node ${nodeId} has no content quads`)
    const x = (quad[0]! + quad[2]! + quad[4]! + quad[6]!) / 4
    const y = (quad[1]! + quad[3]! + quad[5]! + quad[7]!) / 4
    return { x, y }
  }

  private async backendNodeCenter(
    tabId: number,
    backendNodeId: number,
  ): Promise<{ x: number; y: number }> {
    await this.cdp.sendCommand(tabId, 'DOM.enable', {})
    const box = (await this.cdp.sendCommand(tabId, 'DOM.getContentQuads', {
      backendNodeId,
    })) as {
      quads?: number[][]
    }
    const quad = box.quads?.[0]
    if (!quad || quad.length < 8) {
      return this.nodeCenter(tabId, backendNodeId)
    }
    const x = (quad[0]! + quad[2]! + quad[4]! + quad[6]!) / 4
    const y = (quad[1]! + quad[3]! + quad[5]! + quad[7]!) / 4
    return { x, y }
  }
}

function keyEvent(key: string, modifiers: number): Record<string, unknown> {
  const defs: Record<string, [string, string, number]> = {
    enter: ['Enter', 'Enter', 13],
    tab: ['Tab', 'Tab', 9],
    escape: ['Escape', 'Escape', 27],
    backspace: ['Backspace', 'Backspace', 8],
    delete: ['Delete', 'Delete', 46],
    arrowup: ['ArrowUp', 'ArrowUp', 38],
    arrowdown: ['ArrowDown', 'ArrowDown', 40],
    arrowleft: ['ArrowLeft', 'ArrowLeft', 37],
    arrowright: ['ArrowRight', 'ArrowRight', 39],
    home: ['Home', 'Home', 36],
    end: ['End', 'End', 35],
    pageup: ['PageUp', 'PageUp', 33],
    pagedown: ['PageDown', 'PageDown', 34],
    space: ['Space', ' ', 32],
  }
  const def = defs[key.toLowerCase()]
  if (def) {
    return { code: def[0], key: def[1], windowsVirtualKeyCode: def[2], modifiers }
  }
  if (key.length === 1) {
    return {
      code: `Key${key.toUpperCase()}`,
      key,
      windowsVirtualKeyCode: key.toUpperCase().charCodeAt(0),
      text: key,
      unmodifiedText: key,
      modifiers,
    }
  }
  return { code: key, key, windowsVirtualKeyCode: 0, modifiers }
}

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms))
}
