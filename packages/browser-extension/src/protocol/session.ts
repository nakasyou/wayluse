/**
 * Session params merged into every browser-channel request params object
 * ({...methodParams, ...sessionParams} — session params win).
 *
 * `session_id`     — stable conversation/thread scope (required by most methods)
 * `turn_id`        — the current turn; tab ownership is scoped to (session, turn)
 * `session_context`— "live" creates/resumes a session+turn; "cached" requires
 *                    the session to exist and the turn to still be active
 */
export interface SessionParams {
  session_id?: string
  turn_id?: string
  session_context?: 'live' | 'cached'
  request_headers?: Array<{ name: string; value: string }>
  agent_request_header_enabled?: boolean
  browser_surface?: string
  orbit_id?: string
  [key: string]: unknown
}

/** Merge session params into a params object, mirroring sendSessionRequest. */
export function withSessionParams(
  params: Record<string, unknown> | undefined,
  session: SessionParams,
): Record<string, unknown> {
  return { ...params, ...session }
}

/** Fields the session layer reads off a request params object. */
export function requireSessionId(params: unknown): string {
  const id = (params as { session_id?: unknown } | null | undefined)?.session_id
  if (typeof id !== 'string' || id.length === 0) {
    throw new Error('Missing required browser session_id')
  }
  return id
}

export function requireTurnId(params: unknown): string {
  const id = (params as { turn_id?: unknown } | null | undefined)?.turn_id
  if (typeof id !== 'string' || id.length === 0) {
    throw new Error('Missing required browser turn_id')
  }
  return id
}
