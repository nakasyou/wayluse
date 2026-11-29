/** Session/turn registry — the stateful layer behind session_id/turn_id.
 *  Tracks claimed tabs, turn activity, tab marks and session names. */

export interface ClaimedTab {
  tabId: number
  status?: 'handoff' | 'deliverable'
}

interface TurnState {
  turnId: string
  active: boolean
  claimedTabs: Map<number, ClaimedTab>
}

export interface SessionState {
  sessionId: string
  name?: string
  turns: Map<string, TurnState>
  activeTurnId?: string
}

export class SessionRegistry {
  private sessions = new Map<string, SessionState>()

  /** live: create/resume session+turn. cached: require existing active turn. */
  resolve(sessionId: string, turnId: string, context: 'live' | 'cached' = 'live'): TurnState {
    let session = this.sessions.get(sessionId)
    if (context === 'cached' && session == null) {
      throw new Error(`No live session for session_id ${sessionId}`)
    }
    if (session == null) {
      session = { sessionId, turns: new Map() }
      this.sessions.set(sessionId, session)
    }
    let turn = session.turns.get(turnId)
    if (turn == null) {
      if (context === 'cached') throw new Error(`No live turn for turn_id ${turnId}`)
      turn = { turnId, active: true, claimedTabs: new Map() }
      session.turns.set(turnId, turn)
    }
    if (context === 'cached' && !turn.active) {
      throw new Error(`Turn ${turnId} is no longer active`)
    }
    session.activeTurnId = turnId
    return turn
  }

  get(sessionId: string): SessionState | undefined {
    return this.sessions.get(sessionId)
  }

  turn(sessionId: string, turnId: string): TurnState | undefined {
    return this.sessions.get(sessionId)?.turns.get(turnId)
  }

  endTurn(sessionId: string, turnId: string): void {
    const session = this.sessions.get(sessionId)
    const turn = session?.turns.get(turnId)
    if (turn) turn.active = false
    if (session?.activeTurnId === turnId) session.activeTurnId = undefined
  }

  nameSession(sessionId: string, name: string): void {
    let session = this.sessions.get(sessionId)
    if (session == null) {
      session = { sessionId, turns: new Map() }
      this.sessions.set(sessionId, session)
    }
    session.name = name
  }

  /** Close all tabs claimed by the given turn, keeping `keep`. */
  claimedTabIds(sessionId: string, turnId: string): number[] {
    return [...(this.sessions.get(sessionId)?.turns.get(turnId)?.claimedTabs.keys() ?? [])]
  }
}
