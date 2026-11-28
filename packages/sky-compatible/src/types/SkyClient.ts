import type { SkyCompatibleOptions } from '../options.ts'
import type { FullDesktopComputerUseClient } from './full-desktop/FullDesktopComputerUseClient.ts'
import type { WayluseComputerUseClient } from './wayluse/WayluseComputerUseClient.ts'

export type SkyClient = WayluseComputerUseClient | FullDesktopComputerUseClient
export type Options = SkyCompatibleOptions & { target: SkyClient['target'] }
