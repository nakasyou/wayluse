import { optionsFromConfigFile } from './options.ts'
import type { WayluseComputerUseClient } from './types/wayluse/WayluseComputerUseClient.ts'
import { createClient, createLinuxClient, createWayluseClient } from './backend/client.ts'

export type { SkyCompatibleOptions } from './options.ts'
export { createClient, createLinuxClient, createWayluseClient }
export { WayluseClient } from './backend/protocol.ts'

export type { Direction, MouseButton, Point, SkyClient, Options } from './types/index.ts'
export type * as FullDesktop from './types/full-desktop/index.ts'
export type * as Wayluse from './types/wayluse/index.ts'
export type { FullDesktopComputerUseClient, WayluseComputerUseClient } from './types/index.ts'
export * from './ax/index.ts'

let defaultClient: WayluseComputerUseClient | undefined

function lazyClient(): WayluseComputerUseClient {
  defaultClient ??= createWayluseClient(optionsFromConfigFile())
  return defaultClient
}

/**
 * Lazily initialized Wayluse client. OAI_SKY_CONFIG_PATH can supply
 * connection and behavior options. Use createLinuxClient() to select
 * the Linux-compatible client explicitly.
 */
export const sky: WayluseComputerUseClient = new Proxy({} as WayluseComputerUseClient, {
  get(_target, prop, receiver) {
    const client = lazyClient()
    const value = Reflect.get(client, prop, receiver)
    return typeof value === 'function' ? value.bind(client) : value
  },
  has(_target, prop) {
    return prop in lazyClient()
  },
  ownKeys() {
    return Reflect.ownKeys(lazyClient())
  },
  getOwnPropertyDescriptor(_target, prop) {
    return Object.getOwnPropertyDescriptor(lazyClient(), prop)
  },
})
