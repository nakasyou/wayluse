/** Virtual cursor slot (IDs 0–7) managed by `wayluse pointer`. */
export type VirtualPointer = {
  /** Virtual pointer slot ID (0–7). */
  id: number
  /** Display-only cursor label (may be empty). */
  label: string
}

export type CreatePointerInput = {
  /** Optional explicit slot ID (0–7); auto-assigned when omitted. */
  id?: number
  /** Optional display-only cursor label. */
  label?: string
}

export type PointerIdInput = {
  /** Virtual pointer slot ID (0–7). */
  pointer_id: number
}
