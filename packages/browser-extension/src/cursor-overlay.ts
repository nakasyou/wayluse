/**
 * CursorOverlay — the agent's virtual pointer rendered inside the page.
 * The arrow uses the same procedural sprite as the wayluse daemon's
 * pointer_overlay (packages/wayland-use/pointer_sprite.c): a Bézier-path
 * arrow pointing up-left, 50%-alpha fill + white stroke, spring physics
 * (visibility / stretch / scoot rotation), and WAYLUSE_CURSOR_ARRIVED-style
 * moveSequence arrival reporting back to the background worker.
 *
 * Injection model:
 *   background → scripting.executeScript(ISOLATED) → __wayluseCursorRuntime.setState(state)
 *     → springs animate toward {x,y}
 *     → on arrival: sendMessage(WAYLUSE_CURSOR_ARRIVED {moveSequence,...})
 *   background resolves the moveMouse waiter / forwards notifyCursorArrived.
 * State is pushed via executeScript rather than tabs.sendMessage: after a
 * chrome.runtime.reload() the page may still host orphaned runtimes in dead
 * isolated worlds, and direct execution in the live world is unambiguous.
 */

const ARRIVED_MSG = 'WAYLUSE_CURSOR_ARRIVED'
const ARRIVAL_TIMEOUT_MS = 5_000

export interface CursorPoint {
  x: number
  y: number
}

export interface CursorOverlayState {
  /** null hides the cursor */
  cursor: { visible: boolean; x: number; y: number; moveSequence?: number | null } | null
  isVisible: boolean
  sessionId: string | null
  turnId: string | null
  /** skip animation, jump straight to the point */
  animateMovement?: boolean
}

/**
 * Injected into the page. Self-contained — no closure over extension scope.
 * Installs window.__wayluseCursorRuntime with a setState(state) entrypoint and
 * a chrome.runtime.onMessage listener for WAYLUSE_CURSOR_STATE.
 */
export function installCursorRuntime(): boolean {
  interface Spring {
    value: number
    velocity: number
    target: number
    force: number
  }

  interface Runtime {
    setState(state: CursorOverlayState): void
    destroy(): void
  }

  const w = window as unknown as { __wayluseCursorRuntime?: Runtime }
  const gen = Math.random().toString(36).slice(2, 8)
  try {
    w.__wayluseCursorRuntime?.destroy()
  } catch {}

  // A chrome.runtime.reload() orphans the previous generation's runtime in a
  // dead isolated world; its DOM host outlives it and keeps painting a ghost
  // cursor. The DOM is shared across worlds, so evict it — the orphan notices
  // the detached host and stops its own rAF loop.
  for (const el of document.querySelectorAll('#wayluse-agent-cursor-host')) el.remove()

  // -- DOM ------------------------------------------------------------------
  const host = document.createElement('div')
  host.id = 'wayluse-agent-cursor-host'
  host.setAttribute('aria-hidden', 'true')
  const shadow = host.attachShadow({ mode: 'closed' })

  const style = document.createElement('style')
  style.textContent = `
    .overlay{position:fixed;inset:0;overflow:hidden;pointer-events:none;z-index:2147483647}
    .cursor{position:absolute;left:0;top:0;transform-origin:0 0;will-change:transform,opacity,filter}
    .cursor svg{display:block;user-select:none;-webkit-user-drag:none;margin-left:-${4.8}px;margin-top:-${2.6}px}
  `
  const overlay = document.createElement('div')
  overlay.className = 'overlay'
  const cursor = document.createElement('div')
  cursor.className = 'cursor'
  const NS = 'http://www.w3.org/2000/svg'
  const svg = document.createElementNS(NS, 'svg')
  svg.setAttribute('width', '26')
  svg.setAttribute('height', '26')
  svg.setAttribute('viewBox', '0 0 128 128')
  const path = document.createElementNS(NS, 'path')
  path.setAttribute(
    'd',
    'M24 13 C11 10 4 18 9 31 L43 106 C48 118 60 117 64 105 L75 76 ' +
      'C76.33 72 79 68.67 83 66 L109 50 C122 42 121 32 107 29 Z',
  )
  path.setAttribute('fill', '#6699ff')
  path.setAttribute('fill-opacity', '0.5')
  path.setAttribute('stroke', '#ffffff')
  path.setAttribute('stroke-width', '7')
  path.setAttribute('stroke-linejoin', 'round')
  svg.appendChild(path)
  cursor.appendChild(svg)
  overlay.appendChild(cursor)
  shadow.appendChild(style)
  shadow.appendChild(overlay)
  document.documentElement.appendChild(host)

  // -- state ----------------------------------------------------------------
  const spring = (target: number): Spring => ({ value: target, velocity: 0, target, force: 0 })
  const springs = {
    visibility: spring(0),
    stretch: spring(0),
    scootStretch: spring(0),
  }
  // Position/rotation use the same damped-harmonic-oscillator spring as the
  // wayland-use daemon (wayluse.c overlay_spring): analytic integration with
  // ω=28.28, ζ=0.6 — underdamped, so the cursor accelerates, overshoots
  // slightly and settles instead of chasing at constant speed.
  const point: CursorPoint = { x: 0, y: 0 }
  const vel: CursorPoint = { x: 0, y: 0 }
  let target: CursorPoint = { x: 0, y: 0 }
  let hasPosition = false
  let moving = false
  let angle = 0 // radians, offset from the sprite rest pose
  let angleVel = 0
  let targetAngle = 0
  let turnKey: string | null = null
  let pendingSequence: number | null = null
  let arrived = false
  let raf = 0
  let lastTime = 0
  let destroyed = false

  // wayluse sprite: rest pose points up-left at heading -2.236 rad ≈ -128.1°
  const ARROW_REST_RAD = -2.236

  // Exact port of overlay_spring() in packages/wayland-use/wayluse.c:
  // analytic solution of the damped harmonic oscillator, ω=28.28, ζ=0.6.
  function springAxis(pos: number, v: number, tgt: number, dt: number): [number, number] {
    const omega = 28.2842712474619
    const damping = 0.6
    const wd = omega * 0.8
    const decay = Math.exp(-damping * omega * dt)
    const co = Math.cos(wd * dt)
    const si = Math.sin(wd * dt)
    const x = pos - tgt
    const k = (v + damping * omega * x) / wd
    return [tgt + decay * (x * co + k * si), decay * (v * co - (damping * omega * k + wd * x) * si)]
  }

  function step(dt: number): void {
    // critically-damped-ish spring: v += (target - v) * k * dt; dampen velocity
    for (const s of Object.values(springs)) {
      s.velocity += (s.target - s.value) * 90 * dt + s.force * dt
      s.force = 0
      s.velocity *= Math.pow(0.001, dt) // heavy damping
      s.value += s.velocity * dt
      if (Math.abs(s.value - s.target) < 0.0005 && Math.abs(s.velocity) < 0.0005) {
        s.value = s.target
        s.velocity = 0
      }
    }
    if (moving) {
      ;[point.x, vel.x] = springAxis(point.x, vel.x, target.x, dt)
      ;[point.y, vel.y] = springAxis(point.y, vel.y, target.y, dt)
      ;[angle, angleVel] = springAxis(angle, angleVel, targetAngle, dt)
      // squash & stretch follows the actual spring velocity
      const speed = Math.hypot(vel.x, vel.y)
      springs.stretch.target = Math.min(0.08, speed / 40000)
      springs.scootStretch.target = Math.min(0.12, speed / 30000)
    }
    // settle detection like overlay_update(): tiny position error + velocity
    const settled =
      Math.abs(point.x - target.x) < 0.05 &&
      Math.abs(point.y - target.y) < 0.05 &&
      Math.abs(vel.x) < 1 &&
      Math.abs(vel.y) < 1
    if (moving && settled) {
      point.x = target.x
      point.y = target.y
      vel.x = vel.y = 0
      angle = targetAngle
      angleVel = 0
      moving = false
      springs.stretch.target = 0
      springs.scootStretch.target = 0
    }
    if (settled && !arrived && pendingSequence != null) {
      arrived = true
      const seq = pendingSequence
      pendingSequence = null
      chrome.runtime
        .sendMessage({
          type: 'WAYLUSE_CURSOR_ARRIVED',
          moveSequence: seq,
          sessionId: stateRef.sessionId,
          turnId: stateRef.turnId,
        })
        .catch(() => {})
    }
  }

  function render(): void {
    const vis = springs.visibility.value
    const scoot = (angle * 180) / Math.PI
    const stretchTotal = springs.stretch.value + springs.scootStretch.value
    const sx = 1 + stretchTotal
    const sy = 1 - stretchTotal * 0.55
    // tip sits at the element origin (svg is offset by -tip): rotate/scale
    // around the tip like pointer_sprite.c rotates around the heading point
    cursor.style.transform =
      `translate3d(${point.x}px, ${point.y}px, 0)` + ` rotate(${scoot}deg)` + ` scale(${sx}, ${sy})`
    cursor.style.opacity = String(Math.max(0, Math.min(1, vis)))
    cursor.style.filter = 'none'
    overlay.style.display = stateRef.isVisible ? '' : 'none'
    // cross-world debug channel: readable from playwright_evaluate in the main
    // world even though the runtime lives in the isolated world
    host.dataset.wc = JSON.stringify({
      x: Math.round(point.x),
      y: Math.round(point.y),
      tx: Math.round(target.x),
      ty: Math.round(target.y),
      seq: pendingSequence,
      arr: arrived,
      gen,
      dead: destroyed,
    })
  }

  function frame(t: number): void {
    if (destroyed || !host.isConnected) {
      runtime.destroy()
      return
    }
    const dt = Math.min(0.05, lastTime === 0 ? 0.016 : (t - lastTime) / 1000)
    lastTime = t
    step(dt)
    render()
    raf = requestAnimationFrame(frame)
  }

  // -- state application ------------------------------------------------------
  let stateRef: CursorOverlayState = {
    cursor: null,
    isVisible: false,
    sessionId: null,
    turnId: null,
  }

  function setState(state: CursorOverlayState): void {
    const nextTurnKey = state.sessionId == null ? null : `${state.sessionId}:${state.turnId ?? ''}`
    if (nextTurnKey !== turnKey) {
      // turn boundary: reset motion springs like the real impl, but keep the
      // position continuous — teleporting here would skip the visible glide
      turnKey = nextTurnKey
      arrived = true
      pendingSequence = null
    }
    stateRef = state
    if (state.cursor != null) {
      const nx = state.cursor.x
      const ny = state.cursor.y
      const targetChanged = nx !== target.x || ny !== target.y
      if (!hasPosition || state.animateMovement === false) {
        hasPosition = true
        point.x = nx
        point.y = ny
        vel.x = vel.y = 0
        angle = targetAngle
        angleVel = 0
      } else if (targetChanged && Math.hypot(nx - point.x, ny - point.y) > 2) {
        // rotate toward the travel direction along the shortest arc, like
        // ctl_move_pointer_overlay() — computed once per new target
        const desired = Math.atan2(ny - point.y, nx - point.x) - ARROW_REST_RAD
        targetAngle =
          angle + (desired - angle - Math.PI * 2 * Math.round((desired - angle) / (Math.PI * 2)))
        moving = true
      }
      target = { x: nx, y: ny }
      springs.visibility.target = state.cursor.visible && state.isVisible ? 1 : 0
      if (state.cursor.moveSequence != null && state.cursor.visible) {
        pendingSequence = state.cursor.moveSequence
        arrived = false
      }
    } else {
      springs.visibility.target = 0
    }
  }

  const listener = (
    message: { type?: string; state?: CursorOverlayState },
    _sender: unknown,
    sendResponse: (r: { ok: boolean }) => void,
  ): boolean => {
    if (message.type === 'WAYLUSE_CURSOR_STATE') {
      if (message.state == null) {
        sendResponse({ ok: false })
      } else {
        setState(message.state)
        sendResponse({ ok: true })
      }
      return true
    }
    return false
  }
  chrome.runtime.onMessage.addListener(listener)
  raf = requestAnimationFrame(frame)

  const runtime: Runtime = {
    setState,
    destroy() {
      destroyed = true
      cancelAnimationFrame(raf)
      try {
        chrome.runtime.onMessage.removeListener(listener)
      } catch {}
      host.remove()
      if (w.__wayluseCursorRuntime === runtime) w.__wayluseCursorRuntime = undefined
    },
  }
  w.__wayluseCursorRuntime = runtime
  return true
}

// -- background side ---------------------------------------------------------

interface ArrivalWaiter {
  key: string
  resolve: () => void
  cancel: () => void
  promise: Promise<void>
}

export class CursorOverlay {
  private waiters = new Map<string, ArrivalWaiter>()
  private installed = new Set<number>()
  private onArrivedCallback?: (p: {
    moveSequence: number
    sessionId: string
    turnId: string
  }) => void

  constructor() {
    chrome.runtime.onMessage.addListener((message) => {
      const m = message as {
        type?: string
        moveSequence?: number
        sessionId?: string
        turnId?: string
      }
      if (m.type !== ARRIVED_MSG) return
      if (
        typeof m.moveSequence === 'number' &&
        typeof m.sessionId === 'string' &&
        typeof m.turnId === 'string'
      ) {
        this.resolveArrival(m.moveSequence, m.sessionId, m.turnId)
        this.onArrivedCallback?.({
          moveSequence: m.moveSequence,
          sessionId: m.sessionId,
          turnId: m.turnId,
        })
      }
    })
    chrome.tabs.onRemoved.addListener((tabId) => {
      this.installed.delete(tabId)
      for (const [key, waiter] of this.waiters) {
        if (key.startsWith(`${tabId}:`)) {
          waiter.cancel()
          this.waiters.delete(key)
        }
      }
    })
  }

  /** Invoked when the page reports arrival — used to forward notifyCursorArrived. */
  setArrivedListener(
    cb: (p: { moveSequence: number; sessionId: string; turnId: string }) => void,
  ): void {
    this.onArrivedCallback = cb
  }

  private async ensureInstalled(tabId: number): Promise<void> {
    if (this.installed.has(tabId)) return
    await chrome.scripting.executeScript({
      target: { tabId },
      func: installCursorRuntime,
      world: 'ISOLATED',
    })
    this.installed.add(tabId)
  }

  /** Push a full cursor state to the tab's overlay runtime. */
  async setState(tabId: number, state: CursorOverlayState): Promise<boolean> {
    for (let attempt = 0; attempt < 2; attempt++) {
      try {
        await this.ensureInstalled(tabId)
        const res = await chrome.scripting.executeScript({
          target: { tabId },
          world: 'ISOLATED',
          func: (s: CursorOverlayState) => {
            const w = window as unknown as {
              __wayluseCursorRuntime?: { setState(state: CursorOverlayState): void }
            }
            if (!w.__wayluseCursorRuntime) return false
            w.__wayluseCursorRuntime.setState(s)
            return true
          },
          args: [state],
        })
        if (res[0]?.result === true) return true
        // the runtime is gone or destroyed in the page — force reinstall
        this.installed.delete(tabId)
        if (attempt === 1) return false
      } catch {
        this.installed.delete(tabId)
        if (attempt === 1) return false
      }
    }
    return false
  }

  async hide(tabId: number, sessionId: string | null, turnId: string | null): Promise<void> {
    await this.setState(tabId, {
      cursor: null,
      isVisible: true,
      sessionId,
      turnId,
    })
  }

  createArrivalWaiter(
    tabId: number,
    moveSequence: number,
    sessionId: string,
    turnId: string,
  ): ArrivalWaiter {
    const key = `${tabId}:${sessionId}:${turnId}:${moveSequence}`
    let resolve!: () => void
    let reject!: (e: Error) => void
    const promise = new Promise<void>((res, rej) => {
      resolve = res
      reject = rej
    })
    const timer = setTimeout(() => {
      this.waiters.delete(key)
      reject(new Error('Timed out waiting for cursor arrival'))
    }, ARRIVAL_TIMEOUT_MS)
    const waiter: ArrivalWaiter = {
      key,
      promise,
      resolve: () => {
        clearTimeout(timer)
        this.waiters.delete(key)
        resolve()
      },
      cancel: () => {
        clearTimeout(timer)
        this.waiters.delete(key)
        reject(new Error('Cursor arrival cancelled'))
      },
    }
    this.waiters.set(key, waiter)
    return waiter
  }

  /** Called by notifyCursorArrived (host request) or page ARRIVED messages. */
  resolveArrival(moveSequence: number, sessionId: string, turnId: string): void {
    for (const [key, waiter] of this.waiters) {
      if (key.endsWith(`:${sessionId}:${turnId}:${moveSequence}`)) waiter.resolve()
    }
  }
}
