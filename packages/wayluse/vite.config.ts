import { defineConfig } from 'vite-plus'

export default defineConfig({
  pack: {
    entry: ['src/index.ts', 'src/sky.ts'],
    dts: true,
    tsconfig: '../tsconfig.wayluse.json',
    format: ['esm'],
    sourcemap: true,
  },
})
