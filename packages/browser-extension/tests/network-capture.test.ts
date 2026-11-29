import { afterEach, expect, test, vi } from 'vite-plus/test'
import { NetworkCapture } from '../src/network-capture.ts'

function browserEvent<T>() {
  const listeners: Array<(details: T) => void> = []
  return {
    addListener: (listener: (details: T) => void) => listeners.push(listener),
    emit: (details: T) => listeners.forEach((listener) => listener(details)),
  }
}

afterEach(() => vi.unstubAllGlobals())

test('captures redirect hops and pending requests only for the selected tab', async () => {
  const request = {
    tabId: 7,
    requestId: 'r1',
    timeStamp: 100,
    method: 'GET',
    url: 'https://example.test/',
  }
  const before = browserEvent<typeof request>()
  const redirect = browserEvent<typeof request & { redirectUrl: string }>()
  const response = browserEvent<
    typeof request & {
      statusCode: number
      statusLine: string
      responseHeaders: Array<{ name: string; value: string }>
    }
  >()
  vi.stubGlobal('chrome', {
    tabs: { get: vi.fn(), onRemoved: browserEvent<number>() },
    webRequest: {
      onBeforeRequest: before,
      onSendHeaders: browserEvent(),
      onHeadersReceived: response,
      onBeforeRedirect: redirect,
      onCompleted: browserEvent(),
      onErrorOccurred: browserEvent(),
    },
  })
  const capture = new NetworkCapture()
  await capture.start({ tabId: 7 })
  before.emit({ ...request, tabId: 8 })
  before.emit(request)
  response.emit({
    ...request,
    timeStamp: 110,
    statusCode: 302,
    statusLine: 'HTTP/1.1 302 Found',
    responseHeaders: [{ name: 'Set-Cookie', value: 'secret=test' }],
  })
  const redirectUrl = 'https://example.test/next?q=1'
  redirect.emit({ ...request, timeStamp: 115, redirectUrl })
  before.emit({ ...request, url: redirectUrl, timeStamp: 115 })

  const page = capture.search({ tabId: 7, method: 'get', limit: 1 })
  expect(page).toMatchObject({ total: 2, nextOffset: 1, recording: true })
  const first = page.requests[0]
  if (!first) throw new Error('Expected the first redirect hop')
  const second = capture.search({ tabId: 7, offset: page.nextOffset }).requests[0]
  expect(second?.id).not.toBe(first.id)
  expect(capture.search({ tabId: 7, query: '/NEXT', status: 0 }).requests).toEqual([second])
  expect(capture.search({ tabId: 7, status: 302 }).requests).toEqual([first])
  expect(capture.get({ tabId: 7, id: first.id }).response.status).toBe(302)

  const { log } = capture.stop({ tabId: 7 })
  expect(log.version).toBe('1.2')
  expect(log.entries).toHaveLength(2)
  expect(log.entries[0]).toMatchObject({
    time: 15,
    response: { status: 302, redirectURL: redirectUrl, headers: [] },
    _incomplete: false,
  })
  expect(log.entries[1]).toMatchObject({
    request: { url: redirectUrl, queryString: [{ name: 'q', value: '1' }] },
    _incomplete: true,
  })
  before.emit({ ...request, requestId: 'after-stop' })
  expect(capture.search({ tabId: 7 })).toMatchObject({ total: 2, recording: false })
  expect(capture.get({ tabId: 7, id: first.id })).toEqual(log.entries[0])
  expect(() => capture.stop({ tabId: 7 })).toThrow('Network capture is not running')
  await capture.start({ tabId: 7 })
  expect(capture.search({ tabId: 7 }).total).toBe(0)
  expect(() => capture.get({ tabId: 7, id: first.id })).toThrow('Network request not found')
})
