export const FFT_SIZES = [256, 512, 1024, 2048, 4096]
export const ZOOMS = [1, 2, 4, 8]
export const ROW_RATES = [5, 10, 20]
export const STATES = ['off', 'starting', 'running', 'error']
export const clamp = (x, min, max) => Math.min(max, Math.max(min, x))
export const dbfs = byte => byte / 2 - 120
export const level = (byte, scale) => clamp((dbfs(byte) - scale.floor) / scale.range, 0, 1)
export const decimal = (n, digits = 6) => Number(n.toFixed(digits)).toString().replace('.', ',')

export function parseMHz(text, band) {
  const s = String(text).trim()
  if (!/^\d+(?:[.,]\d{1,6})?$/.test(s)) return null
  const n = Number(s.replace(',', '.'))
  return n >= band.minMHz && n <= band.maxMHz ? n : null
}

export function tuneMHz(n, band) {
  return clamp(Math.round(n * 1e6) / 1e6, band.minMHz, band.maxMHz)
}

export function spanFor(band, target) {
  return band.spansKHz.reduce((a, b) => Math.abs(b - target) < Math.abs(a - target) ? b : a)
}

export function validConfig(config, bands) {
  const band = bands?.[config?.band]
  return typeof config?.band === 'string' && ['433', '868'].includes(config.band)
    && Number.isFinite(config.freqMHz) && config.freqMHz >= band?.minMHz && config.freqMHz <= band.maxMHz
    && band.spansKHz.includes(config.spanKHz) && FFT_SIZES.includes(config.fft) && ROW_RATES.includes(config.rowsPerS)
}

export function readStatus(status) {
  const validBands = ['433', '868'].every(key => {
    const b = status?.bands?.[key]
    return typeof b?.available === 'boolean' && Number.isFinite(b.minMHz) && Number.isFinite(b.maxMHz)
      && b.minMHz > 0 && b.maxMHz > b.minMHz && b.maxMHz * 1e6 <= 0xffffffff && Array.isArray(b.spansKHz)
      && b.spansKHz.length > 0 && b.spansKHz.every(v => Number.isFinite(v) && v * 1000 >= 1 && v * 1000 <= 0xffffffff)
  })
  if (!validBands || !validConfig(status, status.bands) || !STATES.includes(status.state)
      || typeof status.error !== 'string' || (status.gen >>> 0) !== status.gen || !Number.isFinite(status.coverage) || status.coverage < 0
      || status.coverage > 1 || !Number.isInteger(status.lost) || status.lost < 0) {
    throw new Error('Ungültiger Spektrumstatus')
  }
  return status
}

// Keep all plot geometry in Hz, including the original axis of each buffered row.
export function axisFor({ freqMHz, spanKHz }) {
  return { center: Math.round(freqMHz * 1e6), rate: Math.round(spanKHz * 1000) }
}
export const hzAt = (axis, fraction) => axis.center + (fraction - 0.5) * axis.rate
export const position = (axis, hz) => (hz - axis.center) / axis.rate + 0.5

export function frequencyTicks(axis, width) {
  const minStep = axis.rate / Math.max(2, width / 78)
  const unit = 10 ** Math.floor(Math.log10(minStep))
  const step = [1, 2, 2.5, 5, 10].find(n => n * unit >= minStep) * unit
  const ticks = []
  for (let hz = Math.ceil(hzAt(axis, 0) / step) * step; hz <= hzAt(axis, 1); hz += step) {
    ticks.push({ x: position(axis, hz), label: decimal(hz / 1e6) })
  }
  return ticks
}

// The CC1101 clocks its raw I/Q words out at the sample rate (= span, 26 MHz divided by an integer).
// Harmonics of that clock show up as steady lines although nobody transmits there.
export function clockLines(axis) {
  const clock = 26e6 / Math.round(26e6 / axis.rate)
  const lines = []
  for (let n = Math.ceil(hzAt(axis, 0) / clock); n * clock <= hzAt(axis, 1); n++) lines.push({ x: position(axis, n * clock), hz: n * clock })
  return lines
}

// Preserve narrow carriers when several FFT bins land on a single screen pixel.
export function pixelValue(row, values, startHz, endHz) {
  const left = position(row, startHz) * values.length
  const right = position(row, endHz) * values.length
  if (right <= 0 || left >= values.length) return null
  const first = Math.max(0, Math.ceil(left))
  const end = Math.min(values.length, Math.ceil(right))
  if (first >= end) return values[clamp(Math.round((left + right) / 2), 0, values.length - 1)]
  let value = values[first]
  for (let i = first + 1; i < end; i++) value = Math.max(value, values[i])
  return value
}

export function maxHold(held, bins) {
  if (!held || held.length !== bins.length) return bins.slice()
  for (let i = 0; i < bins.length; i++) held[i] = Math.max(held[i], bins[i])
  return held
}

// Noise floor (median of the sensitive half) and strongest signal of the given rows. The receiver's
// own clock harmonics are left out: they would set the upper end although nobody transmits there.
export function autoScale(rows, mode) {
  if (!rows.length) return null
  const histogram = new Uint32Array(256)
  let count = 0, peak = 0
  for (const row of rows) {
    const bins = row[mode], n = bins.length
    const clocks = clockLines(row).map(l => l.x * n)
    const near = Math.max(3, 2500 / row.rate * n)
    for (let k = 0; k < n; k++) {
      if (clocks.some(c => Math.abs(k - c) <= near)) continue
      if (k >= n / 4 && k < 3 * n / 4) {
        histogram[bins[k]]++
        count++
      }
      peak = Math.max(peak, bins[k])
    }
  }
  let median = 0
  while (median < 255 && (count -= 2 * histogram[median]) > 0) median++
  const floor = clamp(Math.floor(dbfs(median) - 6), -120, -10)
  return { floor, range: clamp(Math.ceil(dbfs(peak) + 3 - floor), 25, 128) }
}

// Running automatic: follow at once when something is cut off, otherwise only clear changes.
export function followScale(scale, next) {
  if (!next) return scale
  const top = next.floor + next.range - scale.floor - scale.range
  return Math.abs(next.floor - scale.floor) < 3 && top <= 0 && top > -6 ? scale : next
}

// LSP1 rows are views into the response. Validate the entire frame before exposing any row.
export function readSpectrum(buffer) {
  const invalid = () => { throw new Error('Beschädigte oder unvollständige Spektrumdaten') }
  if (!(buffer instanceof ArrayBuffer) || buffer.byteLength < 32) invalid()
  const view = new DataView(buffer)
  const u16 = offset => view.getUint16(offset, true)
  const u32 = offset => view.getUint32(offset, true)
  const fft = u16(4), count = u16(6), seq = u32(8), gen = u32(12)
  const center = u32(16), rate = u32(20), ms = u16(24), state = STATES[view.getUint8(26)], next = u32(28)
  const stride = 4 + 2 * fft
  if (view.getUint32(0) !== 0x4c535031 || !FFT_SIZES.includes(fft) || !state || view.getUint8(27) > 100
      || !center || !rate || !ROW_RATES.includes(1000 / ms) || buffer.byteLength !== 32 + count * stride
      || ((seq + count) >>> 0) !== next) invalid()
  const rows = []
  for (let p = 32; p < buffer.byteLength; p += stride) {
    rows.push({ center, rate, time: u32(p), mean: new Uint8Array(buffer, p + 4, fft), peak: new Uint8Array(buffer, p + 4 + fft, fft) })
  }
  return { fft, seq, gen, center, rate, ms, state, coverage: view.getUint8(27) / 100, next, rows }
}
