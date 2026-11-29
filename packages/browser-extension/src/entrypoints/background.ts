/**
 * wayluse Browser Bridge — MV3 service worker (WXT entrypoint).
 *
 * Connects to the native host (com.wayluse.browser) via Chrome native
 * messaging, exposes the session API + command surface as JSON-RPC request
 * handlers on the browser channel, and forwards browser events back as
 * notifications (onCDPEvent, onCDPDetach, onDownloadChange, onPageEvent,
 * onBrowserTabMentionsInvalidated).
 */
import { defineBackground } from 'wxt/utils/define-background'
import { demuxChannels, JsonRpcPeer } from '../protocol/index.ts'
import { CdpManager, bindCdpEvents } from '../cdp.ts'
import { CommandExecutor } from '../commands.ts'
import { CursorOverlay } from '../cursor-overlay.ts'
import { SessionApi } from '../handlers.ts'
import { NativeTransport } from '../native-transport.ts'
import { SessionRegistry } from '../sessions.ts'

const NATIVE_APP_NAME = 'com.wayluse.browser'

export default defineBackground(() => {
  const transport = new NativeTransport(NATIVE_APP_NAME)
  const { browserTransport } = demuxChannels(transport)
  const peer = new JsonRpcPeer(browserTransport)

  const emit = bindCdpEvents(peer)
  const cdp = new CdpManager(emit)
  const sessions = new SessionRegistry()
  const cursor = new CursorOverlay()
  const executor = new CommandExecutor(cdp, cursor)
  const api = new SessionApi(cdp, sessions, executor, cursor)

  // Page reports arrival → forward notifyCursorArrived to the host (matching
  // the real extension's request) so waitForArrival observers unblock.
  cursor.setArrivedListener((params) => {
    peer.sendRequest('notifyCursorArrived', params).catch(() => {})
  })

  peer.registerRequestHandlerObject(api)

  // Lifecycle heartbeat — also proves the SW is alive in the host log.
  peer.sendNotification('swStarted', { ts: Date.now() })
  chrome.alarms?.onAlarm.addListener((alarm) => {
    if (alarm.name === 'wayluse-keepalive') {
      try {
        peer.sendNotification('swHeartbeat', { ts: Date.now() })
      } catch {}
    }
  })

  // ---- extension → host notifications --------------------------------------------

  let downloadSeq = 0
  chrome.downloads?.onChanged.addListener((delta) => {
    if (delta.id == null) return
    const state = delta.state?.current
    emit('onDownloadChange', {
      id: String(delta.id),
      filename: delta.filename?.current ?? '',
      url: delta.url?.current ?? '',
      status:
        state === 'complete'
          ? 'complete'
          : state === 'interrupted'
            ? 'interrupted'
            : `in_progress:${downloadSeq++}`,
    })
  })

  chrome.tabs.onUpdated.addListener((tabId, _info, tab) => {
    emit('onPageEvent', { type: 'updated', tabId, url: tab.url, title: tab.title })
  })

  chrome.tabs.onRemoved.addListener((tabId) => {
    emit('onPageEvent', { type: 'removed', tabId })
  })

  chrome.tabs.onActivated.addListener(() => {
    emit('onBrowserTabMentionsInvalidated', {})
  })
})
