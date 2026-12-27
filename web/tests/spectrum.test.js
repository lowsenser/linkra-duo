import { test } from 'node:test'
import assert from 'node:assert/strict'
import { createApi, setUnauthorizedHandler } from '../src/lib/http.js'
import { autoScale, followScale, axisFor, clockLines, dbfs, decimal, frequencyTicks, hzAt, level, maxHold, parseMHz, pixelValue,
  position, readSpectrum, readStatus, spanFor, tuneMHz, validConfig } from '../src/lib/spectrum.js'
import { createSpectrumSession } from '../src/lib/spectrumSession.js'
import { createMockSpectrum } from '../mock/spectrum.js'

const base = { band: '433', freqMHz: 433.92, spanKHz: 406.25, fft: 512, rowsPerS: 10 }
const { bands } = createMockSpectrum(0).current()

function packet(gen = 3, count = 2, seq = 0) {
  const size = 4 + 2 * 256
  const buffer = new ArrayBuffer(32 + count * size)
  const d = new DataView(buffer)
  new Uint8Array(buffer).set([76, 83, 80, 49])
  d.setUint16(4, 256, true)
  d.setUint16(6, count, true)
  d.setUint32(8, seq, true)
  d.setUint32(12, gen, true)
  d.setUint32(16, 433920000, true)
  d.setUint32(20, 406250, true)
  d.setUint16(24, 100, true)
  d.setUint8(26, 2)
  d.setUint32(28, seq + count, true)
  for (let i = 0; i < count; i++) {
    const p = 32 + size * i
    d.setUint32(p, 1000 + i * 100, true)
    d.setUint8(p + 4, 32 + i)
    d.setUint8(p + size - 1, 180 + i)
  }
  return buffer
}

test('clock lines sit on the harmonics of the sample clock measured on the device', () => {
  const at = (freqMHz, spanKHz) => clockLines(axisFor({ freqMHz, spanKHz })).map(l => Math.round(l.hz))
  assert.deepEqual(at(868.579167, 406.25), [868562500])
  assert.deepEqual(at(868.579167, 650), [868400000])
  assert.deepEqual(at(868.95, 650), [869050000])
  assert.deepEqual(at(433.92, 406.25), [433875000])
  // 270.833 is a rounded span: the exact clock is 26 MHz / 96
  assert.deepEqual(at(433.92, 270.833), [Math.round(26e6 / 96 * 1602)])
  assert.ok(Math.abs(clockLines(axisFor({ freqMHz: 868.579167, spanKHz: 650 }))[0].x - 0.2244) < 1e-3)
})

test('LSP1 reads little endian metadata, both arrays, empty frames and wrapping seq', () => {
  const p = readSpectrum(packet(7, 2, 0xffffffff))
  assert.deepEqual([p.gen, p.seq, p.next, p.center, p.rate, p.ms, p.state, p.fft],
    [7, 0xffffffff, 1, 433920000, 406250, 100, 'running', 256])
  assert.deepEqual(p.rows.map(r => [r.time, r.mean[0], r.peak[255], r.mean.length]), [[1000, 32, 180, 256], [1100, 33, 181, 256]])
  assert.deepEqual(readSpectrum(packet(0, 0)).rows, [])
})

test('LSP1 rejects malformed headers, inconsistent sequences and any size mismatch', () => {
  const b = packet()
  for (const bad of [null, {}, new Uint8Array(b), ...[0, 4, 31, 32, b.byteLength - 1].map(n => b.slice(0, n)), new ArrayBuffer(b.byteLength + 1)]) {
    assert.throws(() => readSpectrum(bad), /Spektrumdaten/)
  }
  for (const [offset, value, len] of [[0, 42, 1], [4, 128, 2], [6, 65535, 2], [16, 0, 4], [20, 0, 4],
    [24, 0, 2], [26, 9, 1], [27, 101, 1], [28, 99, 4]]) {
    const copy = b.slice(0)
    new DataView(copy)['setUint' + (8 * len)](offset, value, true)
    assert.throws(() => readSpectrum(copy), /Spektrumdaten/)
  }
})

test('MHz input, limits, supported spans and invalid device settings', () => {
  const band = bands['433']
  assert.equal(parseMHz(' 433,935 ', band), 433.935)
  assert.equal(parseMHz('433.920001', band), 433.920001)
  for (const s of ['', 'NaN', '433e0', '433,92.0', '433MHz', '433.1234567', '386.999', '465', '868,3']) {
    assert.equal(parseMHz(s, band), null)
  }
  assert.equal(decimal(869.525), '869,525')
  assert.equal(tuneMHz(464.005, band), 464)
  assert.equal(tuneMHz(386, band), 387)
  assert.equal(tuneMHz(433.92 + 203.125 / 2000, band), 434.021563)
  assert.equal(spanFor(bands['868'], 162.5), 406.25)
  assert.equal(spanFor(band, 203.125), 203.125)
  assert.ok(validConfig(base, bands))
  for (const fields of [{ band: 433 }, { freqMHz: 890 }, { fft: 128 }, { rowsPerS: 1 }, { spanKHz: 650 }]) {
    assert.equal(validConfig({ ...base, ...fields }, bands), false)
  }
  assert.throws(() => readStatus(null))
  assert.throws(() => readStatus({ ...createMockSpectrum(0).current(), gen: -1 }))
})

test('ticks fit narrow and wide axes and the FFT center is bin N/2', () => {
  const axis = axisFor(base)
  assert.equal(hzAt(axis, 128 / 256), 433920000)
  assert.equal(hzAt(axis, 0), 433716875)
  assert.equal(position(axis, 434123125), 1)
  for (const width of [280, 390, 1250]) {
    const ticks = frequencyTicks(axis, width)
    assert.ok(ticks.length >= 2 && ticks.length < width / 60 + 1)
    ticks.forEach((t, i) => {
      assert.ok(t.x >= 0 && t.x <= 1)
      if (i) assert.ok(t.x > ticks[i - 1].x)
      assert.equal(Number(t.label.replace(',', '.')) * 1e6, hzAt(axis, t.x))
    })
  }
})

test('waterfall projects the original bins onto a shifted axis without wrapping or missing narrow peaks', () => {
  const old = { center: 100, rate: 80 }, next = { center: 120, rate: 80 }
  const bins = [1, 2, 3, 4, 90, 6, 7, 8]
  const pixels = Array.from({ length: 8 }, (_, x) => pixelValue(old, bins, hzAt(next, x / 8), hzAt(next, (x + 1) / 8)))
  assert.deepEqual(pixels, [3, 4, 90, 6, 7, 8, null, null])
  assert.equal(pixelValue(old, bins, 80, 120), 90)
  assert.equal(pixelValue(old, bins, 10, 60), null)
})

test('dBFS, clipping, max hold without modifying the source and automatic range', () => {
  assert.deepEqual([0, 1, 240, 255].map(dbfs), [-120, -119.5, 0, 7.5])
  assert.deepEqual([0, 40, 120, 200, 254].map(v => level(v, { floor: -100, range: 80 })), [0, 0, 0.5, 1, 1])
  const a = Uint8Array.of(10, 40)
  const hold = maxHold(null, a)
  assert.deepEqual([...maxHold(hold, [20, 30])], [20, 40])
  assert.deepEqual([...a], [10, 40])
  assert.deepEqual([...maxHold(hold, [3])], [3])
  assert.equal(autoScale([], 'peak'), null)
  // 868,579167 MHz, 406.25 kHz: the clock line at 868,5625 MHz must not set the upper end
  const row = { center: 868579167, rate: 406250, peak: new Uint8Array(512).fill(140) }
  const bin = hz => Math.round((hz - row.center) / row.rate * 512 + 256)
  for (let k = -1; k <= 1; k++) row.peak[bin(868562500) + k] = 178
  assert.deepEqual(autoScale([row], 'peak'), { floor: -56, range: 25 })
  row.peak[bin(868.6e6)] = 200
  assert.deepEqual(autoScale([row], 'peak'), { floor: -56, range: 39 })
  // running: small changes are ignored, a cut off signal or a clear change is not
  const now = { floor: -56, range: 39 }
  assert.equal(followScale(now, null), now)
  assert.equal(followScale(now, { floor: -55, range: 35 }), now)
  assert.deepEqual(followScale(now, { floor: -56, range: 40 }), { floor: -56, range: 40 })
  assert.deepEqual(followScale(now, { floor: -60, range: 43 }), { floor: -60, range: 43 })
  assert.deepEqual(followScale(now, { floor: -56, range: 30 }), { floor: -56, range: 30 })
})

test('binary HTTP returns bytes, handles JSON errors, 401 and abort during body read', async () => {
  let unauthorized = 0
  setUnauthorizedHandler(() => unauthorized++)
  try {
    const bytes = packet()
    const success = createApi(async () => ({ ok: true, arrayBuffer: async () => bytes }))
    assert.equal(await success('/data', { binary: true }), bytes)
    const fail = createApi(async () => ({ ok: false, status: 401, text: async () => '{"error":{"code":"unauthorized","message":"Abgelaufen"}}' }))
    await assert.rejects(fail('/data', { binary: true }), { status: 401, message: 'Abgelaufen' })
    assert.equal(unauthorized, 1)
    const slow = createApi(async (_, { signal }) => ({ ok: true, arrayBuffer: () => new Promise((_, reject) => {
      signal.addEventListener('abort', () => reject(signal.reason))
    }) }))
    await assert.rejects(slow('/data', { binary: true, timeoutMs: 10 }), /Zeitüberschreitung/)
  } finally { setUnauthorizedHandler(null) }
})

test('mock produces real LSP1 frames, honors since, renews only on data and expires at 10 s', () => {
  let time = 0
  const mock = createMockSpectrum(0, () => time)
  const first = mock.start(base)
  assert.ok(mock.borrowed('433') && !mock.borrowed('868'))
  const read = since => readSpectrum(mock.data(since).buffer)
  assert.equal(read(0).next, 0)
  time = 200
  const p = read(0)
  assert.equal(p.rows.length, 2)
  assert.equal(p.rows[1].time, 200)
  assert.deepEqual(read(1).rows[0], p.rows[1])
  assert.equal(read(p.next).rows.length, 0)
  time += 9999
  assert.ok(mock.borrowed('433'))
  time++
  assert.equal(read(0).state, 'off')
  const second = mock.start({ ...base, band: '868', freqMHz: 868.95, fft: 1024, rowsPerS: 20 })
  assert.notEqual(first.gen, second.gen)
  time += 5000
  const fsk = read(0)
  assert.equal(fsk.center, 868950000)
  assert.equal(fsk.rows.length, 64)
  assert.equal(fsk.fft, 1024)
  assert.equal(mock.current().lost, 36)
  assert.equal(mock.stop().state, 'off')
  assert.equal(read(0).rows.length, 0)
})

// Manual one-shot timers and deferred HTTP promises, no sockets or browser.
function harness() {
  let timer, time = 0
  const calls = [], packets = [], errors = [], states = []
  const session = createSpectrumSession({
    now: () => time,
    setTimer(fn, ms) { timer = { fn, ms }; return timer },
    clearTimer(id) { if (timer === id) timer = null },
    request(path, opts) { return new Promise((resolve, reject) => calls.push({ path, opts, resolve, reject })) },
    onStatus() {}, onRows: p => packets.push(p), onError: e => errors.push(e), onState: s => states.push(s),
  })
  return {
    session, calls, packets, errors, states,
    get delay() { return timer?.ms },
    fire() {
      const t = timer
      timer = null
      time += t.ms
      return t.fn()
    },
  }
}

test('session coalesces tunes, serializes requests, ignores late packets and resets since', async () => {
  const h = harness(), mock = createMockSpectrum(0)
  h.session.tune(base, true)
  let done = h.fire()
  h.calls[0].resolve(mock.start(base))
  await done
  done = h.fire()
  h.session.tune({ ...base, freqMHz: 434 })
  h.session.tune({ ...base, freqMHz: 435 })
  assert.equal(h.delay, undefined)
  h.calls[1].resolve(packet(1))
  await done
  assert.equal(h.packets.length, 0)
  assert.equal(h.delay, 180)
  done = h.fire()
  assert.equal(h.calls[2].opts.json.freqMHz, 435)
  h.calls[2].resolve(mock.start(h.calls[2].opts.json))
  await done
  for (const gen of [1, 2]) {
    done = h.fire()
    assert.match(h.calls.at(-1).path, /since=0$/)
    h.calls.at(-1).resolve(packet(gen))
    await done
  }
  assert.equal(h.packets.length, 1)
  assert.equal(h.packets[0].gen, 2)
  h.session.setHidden(true)
  assert.equal(h.delay, undefined)
  h.session.setHidden(false)
  done = h.fire()
  assert.match(h.calls.at(-1).path, /since=2$/)
  h.session.close()
  assert.equal(h.calls.at(-1).opts.signal.aborted, true)
  h.calls.at(-1).reject(new Error('aborted'))
  await done
  assert.match(h.calls.at(-1).path, /spectrum\/stop$/)
  assert.equal(h.calls.at(-1).opts.keepalive, true)
  assert.equal(h.delay, undefined)
})

test('session retries with increasing delays, does not poll after explicit stop', async () => {
  const h = harness(), mock = createMockSpectrum(0)
  h.session.load()
  let prev = 0
  for (let i = 0; i < 4; i++) {
    const done = h.fire()
    h.calls.at(-1).reject(new Error('offline'))
    await done
    assert.ok(h.delay > prev)
    prev = h.delay
  }
  const loaded = h.fire()
  h.calls.at(-1).resolve(mock.start(base))
  await loaded
  assert.equal(h.delay, 0)
  h.session.stop()
  const stopped = h.fire()
  assert.deepEqual(h.calls.at(-1).opts.json, {})
  h.calls.at(-1).resolve(mock.stop())
  await stopped
  assert.equal(h.delay, undefined)
  assert.equal(h.states.at(-1), 'off')
  h.session.close()
  assert.equal(h.calls.length, 6)
})

test('mock keeps fixed RF carriers, short OOK bursts and both FSK peaks at their physical frequencies', () => {
  let time = 0
  const mock = createMockSpectrum(0, () => time)
  mock.start(base)
  time = 3000
  const { rows } = readSpectrum(mock.data(0).buffer)
  function power(row, hz) {
    return dbfs(row.peak[Math.round(position(row, hz) * row.peak.length)])
  }
  assert.ok(rows.every(row => power(row, 433865000) > -55))
  for (const hz of [433935000, 433985000, 433885000]) {
    const bursts = rows.filter(row => power(row, hz) > -65)
    assert.ok(bursts.length >= 1 && bursts.length <= 6)
  }
  mock.start({ ...base, band: '868', freqMHz: 868.95 })
  time += 2000
  const fsk = readSpectrum(mock.data(0).buffer).rows
  assert.ok(fsk.some(row => power(row, 868925000) > -50 && power(row, 868975000) > -50))
  assert.ok(fsk.some(row => power(row, 868925000) < -75 && power(row, 868975000) < -75))
})

test('in-flight retunes cannot replace a newer selection, hidden reads abort and resume at the same cursor', async () => {
  const h = harness(), mock = createMockSpectrum(0)
  h.session.tune(base, true)
  let done = h.fire()
  const next = { ...base, freqMHz: 434.42 }
  h.session.tune(next)
  h.calls[0].resolve(mock.start(base))
  await done
  assert.equal(h.delay, 180)
  done = h.fire()
  assert.deepEqual(h.calls[1].opts.json, next)
  h.calls[1].resolve(mock.start(next))
  await done
  done = h.fire()
  h.session.setHidden(true)
  assert.ok(h.calls[2].opts.signal.aborted)
  h.calls[2].resolve(packet(2))
  await done
  assert.equal(h.packets.length, 0)
  assert.equal(h.delay, undefined)
  h.session.setHidden(false)
  done = h.fire()
  assert.match(h.calls[3].path, /since=0$/)
  const off = packet(2, 0)
  new DataView(off).setUint8(26, 0)
  h.calls[3].resolve(off)
  await done
  assert.equal(h.states.at(-1), 'off')
  assert.equal(h.delay, undefined)
  h.session.close()
  assert.equal(h.calls.length, 4)
})
