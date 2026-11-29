/**
 * Chrome Native Messaging framing: uint32 little-endian length prefix followed
 * by that many UTF-8 bytes of JSON. Works in both Node (stdin/stdout of a
 * spawned host) and browser contexts.
 *
 *   host stdin  ← [len][JSON]...   (extension → host)
 *   host stdout → [len][JSON]...   (host → extension)
 */

const MAX_MESSAGE_BYTES = 1024 * 1024 * 1024 // Chrome's documented hard limit

export function encodeFrame(payload: Uint8Array): Uint8Array {
  const frame = new Uint8Array(4 + payload.length)
  new DataView(frame.buffer).setUint32(0, payload.length, true)
  frame.set(payload, 4)
  return frame
}

const textEncoder = new TextEncoder()
const textDecoder = new TextDecoder()

export function encodeMessage(message: unknown): Uint8Array {
  return encodeFrame(textEncoder.encode(JSON.stringify(message)))
}

export class FrameDecoder {
  private buffer: Uint8Array = new Uint8Array(0)
  private expectedLength: number | undefined

  /** Feed bytes; returns each complete decoded JSON message. */
  push(chunk: Uint8Array): unknown[] {
    const messages: unknown[] = []
    let data = chunk
    if (this.buffer.length > 0) {
      data = new Uint8Array(this.buffer.length + chunk.length)
      data.set(this.buffer, 0)
      data.set(chunk, this.buffer.length)
    }
    let offset = 0
    for (;;) {
      if (this.expectedLength === undefined) {
        if (data.length - offset < 4) break
        this.expectedLength = new DataView(data.buffer, data.byteOffset + offset).getUint32(0, true)
        if (this.expectedLength > MAX_MESSAGE_BYTES) {
          throw new Error(`Native message length ${this.expectedLength} exceeds limit`)
        }
        offset += 4
      }
      if (data.length - offset < this.expectedLength) break
      const body = data.subarray(offset, offset + this.expectedLength)
      offset += this.expectedLength
      this.expectedLength = undefined
      messages.push(JSON.parse(textDecoder.decode(body)))
    }
    this.buffer = data.subarray(offset)
    return messages
  }
}

/** Reusable pair for transports that need a byte→message decoder and encoder. */
export function createFraming(onMessage: (message: never) => void) {
  const decoder = new FrameDecoder()
  return {
    decode(chunk: Uint8Array): void {
      for (const message of decoder.push(chunk)) onMessage(message as never)
    },
    encode: encodeMessage,
  }
}
