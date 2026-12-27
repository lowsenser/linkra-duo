import { api } from './http.js'
import { backoffDelay } from './scheduler.js'
import { readSpectrum, readStatus } from './spectrum.js'

const path = '/api/rf/spectrum'
const stopOptions = { json: {}, keepalive: true, timeoutMs: 2500 }

// One pending operation and one timer. Replacing the operation also invalidates
// the result of an in-flight request, even before the next generation is known.
export function createSpectrumSession({
  onStatus, onRows, onState, onError, onGap, request = api,
  setTimer = setTimeout, clearTimer = clearTimeout, now = Date.now,
}) {
  let pending, timer, busy, hidden = false, closed = false, leased = false
  let gen, since = 0, failures = 0

  function schedule() {
    clearTimer(timer)
    if (!closed && !busy && pending && (!hidden || pending.kind === 'stop')) {
      timer = setTimer(run, Math.max(0, pending.at - now()))
    }
  }

  function queue(kind, config, delay = 0) {
    failures = 0
    pending = { kind, config, at: now() + delay }
    schedule()
  }

  function release() {
    if (leased) request(path + '/stop', stopOptions).catch(() => {})
    leased = false
  }

  async function run() {
    const job = pending
    if (closed || busy || !job || (hidden && job.kind !== 'stop')) return
    const { kind, config } = job
    const ctrl = new AbortController()
    busy = { kind, ctrl }
    try {
      if (kind === 'data') {
        const buffer = await request(path + '/data?since=' + since, { binary: true, timeoutMs: 2500, signal: ctrl.signal })
        if (closed || job !== pending || ctrl.signal.aborted) return
        const packet = readSpectrum(buffer)
        if (packet.gen !== gen) {
          // A stale frame must not advance the cursor or change the UI state.
          if (job.stale) {
            // Another window retuned: leave the module to it and do not stop its measurement.
            leased = false
            pending = null
            onState('off')
            onError('Die Messung wurde in einem anderen Fenster umgestellt.')
            return
          }
          job.stale = true
          job.at = now() + 100
          return
        }
        onState(packet.state)
        if (packet.state === 'off' || packet.state === 'error') {
          leased = false
          pending = null
          onError(packet.state === 'off' ? 'Messung vom Gerät beendet.' : 'Fehler bei der Messung.')
          return
        }
        const gap = (packet.seq - since) >>> 0
        if (since && gap && gap < 0x80000000) onGap?.(gap)
        since = packet.next
        if (packet.rows.length) onRows(packet)
        queue('data', null, Math.max(20, packet.ms - (now() - job.at)))
      } else {
        const stopping = kind === 'stop'
        if (kind === 'tune') leased = true
        const result = await request(stopping ? path + '/stop' : path,
          stopping ? stopOptions : { json: config, timeoutMs: 3000, signal: ctrl.signal })
        if (closed || job !== pending) return
        const status = readStatus(result)
        if (stopping && status.state !== 'off') throw new Error('Modul noch belegt')
        leased = status.state === 'running' || status.state === 'starting'
        gen = status.gen
        since = 0
        pending = null
        onStatus(status, kind)
        onState(status.state)
        if (leased) queue('data')
        if (status.state === 'error') {
          onError(status.error || 'Fehler beim Starten der Messung.')
          return
        }
      }
      onError('')
    } catch (error) {
      if (closed || job !== pending || ctrl.signal.aborted) return
      const delay = backoffDelay(++failures, 500, 5000)
      job.at = now() + delay
      onError(error.message + ' · Neuer Versuch in ' + Math.ceil(delay / 1000) + ' s')
    } finally {
      busy = null
      if (closed) release()
      else schedule()
    }
  }

  return {
    load() { queue('status') },
    tune(config, immediate = false) {
      onState('starting')
      queue('tune', config, immediate ? 0 : 180)
    },
    stop() {
      onState('stopping')
      queue('stop')
      if (busy?.kind === 'data') busy.ctrl.abort()
    },
    setHidden(value) {
      hidden = value
      if (hidden && busy?.kind === 'data') busy.ctrl.abort()
      schedule()
    },
    close() {
      closed = true
      clearTimer(timer)
      // A stop already sent with keepalive survives pagehide.
      if (busy?.kind === 'stop') leased = false
      else if (busy) busy.ctrl.abort()
      else release()
    },
  }
}
