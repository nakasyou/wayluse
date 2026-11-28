import { describe, expect, it } from 'vite-plus/test'
import { ActionSettler } from '../src/backend/action-settler.ts'

describe('ActionSettler', () => {
  it('returns immediately before any defer', async () => {
    const settler = new ActionSettler(50)
    const start = Date.now()
    await settler.wait()
    expect(Date.now() - start).toBeLessThan(50)
  })

  it('waits out the quiet period after defer', async () => {
    const settler = new ActionSettler(40)
    settler.defer()
    const start = Date.now()
    await settler.wait()
    expect(Date.now() - start).toBeGreaterThanOrEqual(35)
  })

  it('extends the quiet period on repeated defer', async () => {
    const settler = new ActionSettler(60)
    settler.defer()
    await new Promise((r) => setTimeout(r, 30))
    settler.defer()
    const start = Date.now()
    await settler.wait()
    expect(Date.now() - start).toBeGreaterThanOrEqual(25)
  })

  it('is disabled at 0ms', async () => {
    const settler = new ActionSettler(0)
    settler.defer()
    const start = Date.now()
    await settler.wait()
    expect(Date.now() - start).toBeLessThan(20)
  })
})
