/**
 * Session API — the request/notification surface an extension exposes to the
 * host on the browser channel (mirrors the pE handler object in
 * background.js). Params below exclude session params, which are merged in
 * separately.
 */

export interface SessionTab {
  id: number
  active?: boolean
  title?: string
  url?: string
  windowId?: number
  favIconUrl?: string
  status?: string
  providerTabId?: string
  [key: string]: unknown
}

export interface CapabilityInfo {
  id: string
  description: string
}

export interface BrowserRuntimeInfo {
  family: string
  name: string
  version: string
  type: 'extension'
  browserTabMentions?: unknown
  apiSupportOverrides?: Record<string, boolean>
  agentRequestHeaderEnabled?: boolean
  requestHeadersVersion?: number
  capabilities: {
    browser: CapabilityInfo[]
    tab: CapabilityInfo[]
  }
  metadata: {
    extensionId: string
    extensionInstanceId: string
    [key: string]: unknown
  }
  [key: string]: unknown
}

export interface CdpEventSource {
  tabId?: number
  sessionId?: string
  targetId?: string
}

/** host → extension session methods */
export const SESSION_METHODS = [
  'ping',
  'getInfo',
  'getTabs',
  'getUserTabs',
  'getUserHistory',
  'getTabContext',
  'executeTabRead',
  'getBookmarks',
  'getRecentlyClosedSessions',
  'getTopSites',
  'createNotification',
  'createTab',
  'claimUserTab',
  'markTab',
  'finalizeTabs',
  'nameSession',
  'turnEnded',
  'focusTab',
  'getCommittedTabUrl',
  'executeCdp',
  'startNetworkCapture',
  'stopNetworkCapture',
  'searchNetworkRequests',
  'getNetworkRequest',
  'attach',
  'attachTarget',
  'detach',
  'detachTarget',
  'attachBrowserUseNetworkPolicy',
  'detachBrowserUseNetworkPolicy',
  'executeUnhandledCommand',
  'moveMouse',
  'notifyCursorArrived',
  'allowDownload',
  'setBlobDownloadOrigin',
  'browserAuthNewTargetProtection',
  'getSiwcAccountContext',
  'issueSiwcBrowserGrant',
  'installSiwcBrowserGrantCookie',
] as const

export type SessionMethod = (typeof SESSION_METHODS)[number]

/** extension → host notifications */
export const EXTENSION_EVENTS = [
  'onCDPEvent',
  'onCDPDetach',
  'onDownloadChange',
  'onPageEvent',
  'onBrowserTabMentionsInvalidated',
  'webMcpToolInvoked',
] as const

export type ExtensionEvent = (typeof EXTENSION_EVENTS)[number]

export interface OnCdpEventParams {
  source: CdpEventSource
  method: string
  params?: unknown
}

export interface OnDownloadChangeParams {
  id: string
  filename: string
  url: string
  status: string
}

export interface OnPageEventParams {
  session_id: string
  tabId: number
  [key: string]: unknown
}
