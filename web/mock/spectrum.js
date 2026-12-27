import { axisFor, clamp, hzAt, STATES } from '../src/lib/spectrum.js'

const bands = {
  '433': { available: true, minMHz: 387, maxMHz: 464, spansKHz: [162.5, 203.125, 232.143, 270.833, 325, 406.25] },
  '868': { available: true, minMHz: 779, maxMHz: 928, spansKHz: [406.25, 541.667, 650] },
}

const encode = db => clamp(Math.round(2 * (db + 120)), 0, 255)

function writeRow(out, offset, axis, fft, time) {
  out.writeUInt32LE(time >>> 0, offset)
  // Fixed RF frequencies, independent of the receiver's current tuning.
  const signals = [[433865000, 1100, -49, 3]]
  if (time % 2400 < 250) signals.push([433935000, 3500, -36, 13])
  if ((time + 700) % 3100 < 300) signals.push([433985000, 4000, -46, 10])
  if ((time + 1600) % 4100 < 220) signals.push([433885000, 2600, -57, 14])
  if (time % 2100 < 340) {
    const shift = 5 * Math.sin(time / 40)
    signals.push([868925000, 13000, -40 + shift, 8], [868975000, 13000, -40 - shift, 8])
  }
  for (let k = 0; k < fft; k++) {
    const hz = hzAt(axis, k / fft)
    const loss = 18 * Math.max(0, Math.abs(k / fft - 0.5) * 4 - 1) ** 2
    let mean = -101 + Math.random() * 7
    let peak = mean + 3 + Math.random() * 7
    for (const [freq, width, power, crest] of signals) {
      const db = power - 6 * ((hz - freq) / width) ** 2 + Math.random() * 2
      mean = Math.max(mean, db)
      peak = Math.max(peak, db + crest)
    }
    out[offset + 4 + k] = encode(mean - loss)
    out[offset + 4 + fft + k] = encode(peak - loss)
  }
}

// Produce rows on demand, retaining a bounded window for repeated since requests.
export function createMockSpectrum(boot, now = Date.now) {
  let status = { state: 'off', error: '', band: '433', freqMHz: 433.92, spanKHz: 406.25,
    fft: 512, rowsPerS: 10, coverage: 0.45, lost: 0, gen: 0, bands }
  let started, expires, next, delivered
  const rows = new Map()
  function stop() {
    status.state = 'off'
    next = delivered = 0
    rows.clear()
    return status
  }
  stop()

  function current() {
    if (status.state === 'running' && now() >= expires) stop()
    return status
  }

  function start({ band, freqMHz, spanKHz, fft, rowsPerS }) {
    stop()
    started = now()
    expires = started + 10000
    status = { ...status, state: 'running', band, freqMHz, spanKHz, fft, rowsPerS, lost: 0, gen: (status.gen + 1) >>> 0 }
    return status
  }

  function data(since) {
    const { state, fft, gen, rowsPerS } = current()
    const axis = axisFor(status)
    const ms = 1000 / rowsPerS, stride = 4 + 2 * fft
    if (state === 'running') {
      expires = now() + 10000
      next = Math.floor((now() - started) / ms)
    }
    const oldest = Math.max(0, next - 64)
    status.lost += Math.max(0, oldest - delivered)
    delivered = next
    for (const seq of rows.keys()) if (seq < oldest) rows.delete(seq)
    const first = clamp(since, oldest, next)
    const out = Buffer.alloc(32 + (next - first) * stride)
    out.write('LSP1')
    out.writeUInt16LE(fft, 4)
    out.writeUInt16LE(next - first, 6)
    out.writeUInt32LE(first, 8)
    out.writeUInt32LE(gen, 12)
    out.writeUInt32LE(axis.center, 16)
    out.writeUInt32LE(axis.rate, 20)
    out.writeUInt16LE(ms, 24)
    out[26] = STATES.indexOf(state)
    out[27] = state === 'running' ? 40 : 0
    out.writeUInt32LE(next, 28)
    for (let seq = first; seq < next; seq++) {
      if (!rows.has(seq)) {
        const row = Buffer.alloc(stride)
        writeRow(row, 0, axis, fft, started - boot + (seq + 1) * ms)
        rows.set(seq, row)
      }
      rows.get(seq).copy(out, 32 + (seq - first) * stride)
    }
    return out
  }
  return { current, start, stop, data, borrowed: band => current().state === 'running' && status.band === band }
}
