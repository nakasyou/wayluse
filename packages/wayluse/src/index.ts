#!/usr/bin/env node
import { createRequire } from 'node:module'
import { arch, argv, execve, exit, platform } from 'node:process'

if (platform !== 'linux' || (arch !== 'x64' && arch !== 'arm64')) {
  console.error(
    `wayluse: unsupported platform ${platform}-${arch}; requires Linux x64 or arm64 with glibc`,
  )
  exit(1)
}

if (!execve) {
  console.error('wayluse: requires Node.js 22.18 or newer, or Bun with process.execve support')
  exit(1)
}

const nativePackage = `@nakasyou/wayluse-linux-${arch}`
const require = createRequire(import.meta.url)
let binary: string
try {
  binary = require.resolve(`${nativePackage}/bin`)
} catch {
  console.error(
    `wayluse: ${nativePackage} is missing; install wayluse with optional dependencies enabled on glibc Linux`,
  )
  exit(1)
}

execve(binary, [binary, ...argv.slice(2)])
