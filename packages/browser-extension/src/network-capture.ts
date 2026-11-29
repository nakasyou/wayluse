const MAX_ENTRIES = 1000
// Chrome native messaging limits messages from the extension, and local clients also
// benefit from a predictable upper bound when requesting a HAR.
const MAX_HAR_BYTES = 900_000
const encoder = new TextEncoder()

function parseTabId(params: unknown): number {
  if (typeof params === 'object' && params !== null && 'tabId' in params) {
    const { tabId } = params
    if (typeof tabId === 'number' && Number.isSafeInteger(tabId) && tabId >= 0) return tabId
  }
  throw new Error('A numeric tabId is required')
}

function readField(params: unknown, key: string): unknown {
  if (typeof params === 'object' && params !== null && Object.hasOwn(params, key)) {
    return Object.getOwnPropertyDescriptor(params, key)?.value
  }
  return undefined
}

function readString(params: unknown, key: string): string | undefined {
  const value = readField(params, key)
  if (value === undefined || typeof value === 'string') return value
  throw new Error(`${key} must be a string`)
}

function readInteger(params: unknown, key: string, max: number): number | undefined {
  const value = readField(params, key)
  if (value === undefined) return undefined
  if (typeof value === 'number' && Number.isInteger(value) && value >= 0 && value <= max) {
    return value
  }
  throw new Error(`${key} must be an integer between 0 and ${max}`)
}

function headers(values: chrome.webRequest.HttpHeader[] = []) {
  return values
    .filter(({ name }) => !/^(cookie|set-cookie|authorization|proxy-authorization)$/i.test(name))
    .flatMap(({ name, value }) => (value === undefined ? [] : [{ name, value }]))
}

function createEntry(details: chrome.webRequest.OnBeforeRequestDetails) {
  const url = new URL(details.url)
  return {
    _id: crypto.randomUUID(),
    startedDateTime: new Date(details.timeStamp).toISOString(),
    time: 0,
    request: {
      method: details.method,
      url: details.url,
      httpVersion: '',
      cookies: [],
      headers: headers(),
      queryString: Array.from(url.searchParams, ([name, value]) => ({ name, value })),
      headersSize: -1,
      bodySize: -1,
    },
    response: {
      status: 0,
      statusText: '',
      httpVersion: '',
      cookies: [],
      headers: headers(),
      content: { size: 0, mimeType: '' },
      redirectURL: '',
      headersSize: -1,
      bodySize: -1,
    },
    cache: {},
    timings: { send: 0, wait: 0, receive: 0 },
    _error: '',
    _incomplete: true,
  }
}

type Entry = ReturnType<typeof createEntry>
type Capture = {
  entries: Entry[]
  pending: Map<string, { entry: Entry; startedAt: number; headersAt?: number }>
  droppedEntries: number
  recording: boolean
}

export class NetworkCapture {
  private captures = new Map<number, Capture>()

  constructor() {
    const filter = { urls: ['http://*/*', 'https://*/*'] }
    chrome.webRequest.onBeforeRequest.addListener((details) => {
      const capture = this.captures.get(details.tabId)
      if (!capture?.recording) return
      if (capture.entries.length >= MAX_ENTRIES) {
        capture.droppedEntries++
        return
      }
      const entry = createEntry(details)
      capture.entries.push(entry)
      capture.pending.set(details.requestId, { entry, startedAt: details.timeStamp })
    }, filter)

    chrome.webRequest.onSendHeaders.addListener(
      (details) => {
        const pending = this.captures.get(details.tabId)?.pending.get(details.requestId)
        if (pending) pending.entry.request.headers = headers(details.requestHeaders)
      },
      filter,
      ['requestHeaders'],
    )

    chrome.webRequest.onHeadersReceived.addListener(
      (details) => {
        const pending = this.captures.get(details.tabId)?.pending.get(details.requestId)
        if (!pending) return
        const [httpVersion = '', , ...statusText] = details.statusLine.split(' ')
        const response = pending.entry.response
        response.status = details.statusCode
        response.statusText = statusText.join(' ')
        response.httpVersion = httpVersion
        response.headers = headers(details.responseHeaders)
        response.content.mimeType =
          response.headers.find(({ name }) => name.toLowerCase() === 'content-type')?.value ?? ''
        pending.headersAt = details.timeStamp
      },
      filter,
      ['responseHeaders'],
    )

    chrome.webRequest.onBeforeRedirect.addListener((details) => {
      this.finish(details, details.redirectUrl)
    }, filter)
    chrome.webRequest.onCompleted.addListener((details) => this.finish(details), filter)
    chrome.webRequest.onErrorOccurred.addListener((details) => {
      this.finish(details, '', details.error)
    }, filter)
    chrome.tabs.onRemoved.addListener((tabId) => {
      this.captures.delete(tabId)
    })
  }

  async start(params: unknown) {
    const tabId = parseTabId(params)
    await chrome.tabs.get(tabId)
    if (this.captures.get(tabId)?.recording) {
      throw new Error('Network capture is already running for this tab')
    }
    this.captures.set(tabId, {
      entries: [],
      pending: new Map(),
      droppedEntries: 0,
      recording: true,
    })
    return { tabId }
  }

  stop(params: unknown) {
    const tabId = parseTabId(params)
    const capture = this.captures.get(tabId)
    if (!capture?.recording) throw new Error('Network capture is not running for this tab')
    capture.recording = false
    capture.pending.clear()

    const entries: Entry[] = []
    let bytes = 0
    let droppedEntries = capture.droppedEntries
    for (const entry of capture.entries) {
      const size = encoder.encode(JSON.stringify(entry)).length + 1
      if (bytes + size > MAX_HAR_BYTES) {
        droppedEntries++
        continue
      }
      bytes += size
      entries.push(entry)
    }
    return {
      log: {
        version: '1.2',
        creator: { name: 'Wayluse', version: '0.1.0' },
        entries,
        _droppedEntries: droppedEntries,
      },
    }
  }

  search(params: unknown) {
    const capture = this.getCapture(params)
    const query = readString(params, 'query')?.toLowerCase()
    const method = readString(params, 'method')?.toUpperCase()
    const status = readInteger(params, 'status', 999)
    const offset = readInteger(params, 'offset', MAX_ENTRIES) ?? 0
    const limit = readInteger(params, 'limit', 100) ?? 50
    if (limit === 0) throw new Error('limit must be between 1 and 100')

    const matches = capture.entries.filter(
      (entry) =>
        (query === undefined || entry.request.url.toLowerCase().includes(query)) &&
        (method === undefined || entry.request.method === method) &&
        (status === undefined || entry.response.status === status),
    )
    const requests = matches.slice(offset, offset + limit).map((entry) => ({
      id: entry._id,
      url: entry.request.url.slice(0, 1000),
      urlTruncated: entry.request.url.length > 1000,
      method: entry.request.method,
      status: entry.response.status,
      startedDateTime: entry.startedDateTime,
      time: entry.time,
      incomplete: entry._incomplete,
    }))
    const next = offset + requests.length
    return {
      requests,
      total: matches.length,
      nextOffset: next < matches.length ? next : null,
      recording: capture.recording,
      droppedEntries: capture.droppedEntries,
    }
  }

  get(params: unknown) {
    const capture = this.getCapture(params)
    const id = readString(params, 'id')
    if (!id) throw new Error('A request id is required')
    const entry = capture.entries.find((entry) => entry._id === id)
    if (!entry) throw new Error('Network request not found')
    if (encoder.encode(JSON.stringify(entry)).length > MAX_HAR_BYTES) {
      throw new Error('Network request details exceed the browser bridge size limit')
    }
    return entry
  }

  private getCapture(params: unknown): Capture {
    const capture = this.captures.get(parseTabId(params))
    if (!capture) throw new Error('No network capture for this tab')
    return capture
  }

  private finish(
    details: { tabId: number; requestId: string; timeStamp: number },
    redirectURL = '',
    error = '',
  ) {
    const pending = this.captures.get(details.tabId)?.pending
    const request = pending?.get(details.requestId)
    if (!request) return
    pending?.delete(details.requestId)
    const { entry, startedAt, headersAt } = request
    entry.time = Math.max(0, details.timeStamp - startedAt)
    entry.timings.wait = Math.min(
      entry.time,
      Math.max(0, (headersAt ?? details.timeStamp) - startedAt),
    )
    entry.timings.receive = entry.time - entry.timings.wait
    entry.response.redirectURL = redirectURL
    entry._error = error
    entry._incomplete = false
  }
}
