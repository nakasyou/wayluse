import { readFileSync, writeFileSync } from 'node:fs'

const [current, bump] = process.argv.slice(2)
const match = /^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/.exec(current ?? '')
const part = ['major', 'minor', 'patch'].indexOf(bump)
if (!match || part < 0) {
  throw new Error('Expected a stable npm version and a major, minor, or patch bump')
}

const version = match
  .slice(1)
  .map((value, index) => (index < part ? value : index === part ? BigInt(value) + 1n : 0))
  .join('.')

const cliPath = 'packages/wayluse/package.json'
const cli = JSON.parse(readFileSync(cliPath, 'utf8'))
for (const arch of ['x64', 'arm64']) {
  const path = `packages/wayluse-linux-${arch}/package.json`
  const native = JSON.parse(readFileSync(path, 'utf8'))
  native.version = version
  cli.optionalDependencies[native.name] = version
  writeFileSync(path, JSON.stringify(native, null, 2) + '\n')
}

cli.version = version
writeFileSync(cliPath, JSON.stringify(cli, null, 2) + '\n')

const cargoPath = 'packages/wayluse/Cargo.toml'
const cargo = readFileSync(cargoPath, 'utf8')
writeFileSync(cargoPath, cargo.replace(/^version = "[^"]+"$/m, `version = "${version}"`))

console.log(version)
