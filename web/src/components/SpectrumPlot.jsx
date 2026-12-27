import { useLayoutEffect, useRef, useState } from 'preact/hooks'
import { axisFor, clockLines, hzAt, position, frequencyTicks, decimal, level, dbfs, pixelValue, maxHold, autoScale, clamp } from '../lib/spectrum'
import { theme, variant } from '../lib/prefs'

const HEIGHT = 172
const COLORS = [[5, 12, 26], [22, 52, 104], [4, 137, 176], [56, 221, 201], [253, 200, 74], [255, 247, 224]]
const gradient = 'linear-gradient(90deg, ' + COLORS.map(rgb => 'rgb(' + rgb.join(',') + ')').join(',') + ')'

function palette(scale) {
  const rgba = new Uint8ClampedArray(256 * 4)
  for (let value = 0; value < 256; value++) {
    const t = level(value, scale) * (COLORS.length - 1)
    const i = Math.min(COLORS.length - 2, Math.floor(t))
    rgba.set([...COLORS[i].map((c, j) => c + (COLORS[i + 1][j] - c) * (t - i)), 255], value * 4)
  }
  return new Uint32Array(rgba.buffer)
}

function drawWaterfall(canvas, rows, axis, mode, colors, line, added) {
  const { width, height } = canvas
  const ctx = canvas.getContext('2d')
  const count = Math.min(added, height)
  if (count < height) {
    ctx.globalCompositeOperation = 'copy'      // also moves the empty parts of rows with another axis
    ctx.drawImage(canvas, 0, 0, width, height - count, 0, count, width, height - count)
    ctx.globalCompositeOperation = 'source-over'
  }
  ctx.clearRect(0, 0, width, count)
  const pixels = new Uint32Array(line.data.buffer)
  const dx = axis.rate / width, start = hzAt(axis, 0)
  for (let y = 0; y < Math.min(rows.length, count); y++) {
    const row = rows[y]
    if (Math.abs(row.center - axis.center) >= (row.rate + axis.rate) / 2) continue
    for (let x = 0; x < width; x++) {
      const hz = start + x * dx
      const value = pixelValue(row, row[mode], hz, hz + dx)
      pixels[x] = value === null ? 0 : colors[value]
    }
    ctx.putImageData(line, 0, y)
  }
}

function drawCurve(canvas, width, row, mode, held, scale, axis) {
  const ctx = canvas.getContext('2d')
  ctx.setTransform(canvas.width / width, 0, 0, canvas.height / HEIGHT, 0, 0)
  ctx.clearRect(0, 0, width, HEIGHT)
  if (!row) return
  const style = getComputedStyle(canvas)
  function trace(values, color, weight) {
    ctx.beginPath()
    for (let k = 0; k < values.length; k++) {
      const x = position(axis, hzAt(row, k / values.length)) * width
      ctx.lineTo(x, (1 - level(values[k], scale)) * HEIGHT)
    }
    ctx.strokeStyle = 'rgb(' + style.getPropertyValue(color) + ')'
    ctx.lineWidth = weight
    ctx.stroke()
  }
  if (held) trace(held, '--warn', 1)
  trace(row[mode], '--accent', 1.5)
}

export function SpectrumPlot({ plot, config, zoom, scale, mode, hold, step, center }) {
  const wheelSum = useRef(0)
  const box = useRef(), curve = useRef(), waterfall = useRef()
  const history = useRef({ rows: [], latest: null, held: null })
  const [width, setWidth] = useState(0)
  const [cursor, setCursor] = useState(null)
  const full = axisFor(config)                                  // what is measured
  const axis = { center: full.center, rate: full.rate / zoom }    // what is shown
  const edge = f => clamp(position(axis, hzAt(full, f)), 0, 1) * 100 + '%'
  const ticks = width ? frequencyTicks(axis, width) : []
  const dark = theme.value, design = variant.value
  const { rows } = history.current

  useLayoutEffect(() => {
    const resize = () => setWidth(box.current.clientWidth)
    const observer = new ResizeObserver(resize)
    observer.observe(box.current)
    resize()
    return () => observer.disconnect()
  }, [])

  useLayoutEffect(() => { history.current.held = null }, [mode, hold])

  useLayoutEffect(() => {
    const data = history.current
    const colors = palette(scale)
    const height = waterfall.current.height
    const ratio = Math.min(2, window.devicePixelRatio || 1)
    const line = width && waterfall.current.getContext('2d').createImageData(Math.round(width * ratio), 1)
    const repaint = count => {
      if (width) {
        if (count) drawWaterfall(waterfall.current, rows, axis, mode, colors, line, count)
        drawCurve(curve.current, width, data.latest, mode, data.held, scale, axis)
      }
      // Only a stationary pointer needs a new text readout as rows move past.
      setCursor(prev => prev && { ...prev })
    }
    curve.current.width = Math.round(width * ratio)
    curve.current.height = Math.round(HEIGHT * ratio)
    waterfall.current.width = Math.round(width * ratio)
    repaint(height)
    plot.current = {
      append(packet) {
        for (const row of packet.rows) {
          if (hold) data.held = maxHold(data.held, row[mode])
          data.latest = row
          rows.unshift(row)
        }
        if (rows.length > height) rows.length = height
        repaint(packet.rows.length)
      },
      reset(clear = false) {
        data.held = data.latest = null
        if (clear) rows.length = 0
        repaint(clear ? height : 0)
      },
      auto() {
        const recent = rows.slice(0, 100).filter(r => r.center === full.center && r.rate === full.rate && r.mean.length === config.fft)
        if (recent.length && data.held?.length === config.fft) recent.push({ ...full, [mode]: data.held })
        return autoScale(recent, mode)
      },
    }
    return () => { plot.current = null }
  }, [width, axis.center, axis.rate, mode, hold, scale, dark, design, config.fft])

  function locate(event) {
    const bounds = box.current.getBoundingClientRect()
    const fraction = (event.clientX - bounds.left) / bounds.width
    const water = waterfall.current.getBoundingClientRect()
    const y = Math.floor((event.clientY - water.top) * waterfall.current.height / water.height)
    return { fraction, y }
  }

  function readout() {
    if (!cursor || !width) return decimal(config.freqMHz) + ' MHz'
    const { fraction, y } = cursor
    const hz = hzAt(axis, fraction)
    const row = y < 0 ? history.current.latest : rows[y]
    const x = Math.floor(fraction * width)
    const value = row && pixelValue(row, row[mode], hzAt(axis, x / width), hzAt(axis, (x + 1) / width))
    return decimal(hz / 1e6) + ' MHz · ' + (value == null ? '—' : decimal(dbfs(value)) + ' dBFS')
  }

  const keyDown = e => {
    if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return
    e.preventDefault()
    step(e.key === 'ArrowLeft' ? -1 : 1)
  }
  const wheel = e => {
    // Without focus the wheel scrolls the page; a trackpad sends many small deltas
    if (!e.deltaY || e.ctrlKey || e.metaKey || document.activeElement !== box.current) return
    e.preventDefault()
    wheelSum.current += e.deltaMode ? e.deltaY * 40 : e.deltaY
    if (Math.abs(wheelSum.current) < 60) return
    step(wheelSum.current < 0 ? 1 : -1)
    wheelSum.current = 0
  }

  return (
    <div class="select-none text-[11px] text-muted num">
      <div class="flex items-center justify-between mb-2 gap-1">
        <span>dBFS</span>
        <span class="font-mono text-fg text-xs">{readout()}</span>
      </div>
      <div class="pl-11 pr-1">
        <div ref={box} tabIndex={0} role="group" aria-label="Spektrum und Wasserfall. Pfeiltasten links und rechts zum Abstimmen."
          class="relative cursor-crosshair"
          onKeyDown={keyDown} onWheel={wheel}
          onClick={e => { box.current.focus({ preventScroll: true }); center(hzAt(axis, locate(e).fraction) / 1e6) }}
          onPointerMove={e => setCursor(locate(e))} onPointerLeave={() => setCursor(null)}>
          <div class="relative bg-panel" style={{ height: HEIGHT }}>
            {[0, 0.25, 0.5, 0.75, 1].map(f => (
              <div key={f} class="absolute w-full border-t border-line/80" style={{ top: f * 100 + '%' }}>
                <span class="absolute right-full pr-1.5 -translate-y-1/2 whitespace-nowrap">{decimal(scale.floor + (1 - f) * scale.range, 2)}</span>
              </div>
            ))}
            {ticks.map(t => <span key={t.label} class="absolute inset-y-0 border-l border-line/70" style={{ left: t.x * 100 + '%' }} />)}
            <canvas ref={curve} class="relative block w-full h-full" aria-label="Spektrumkurve" />
            {clockLines(full).map(l => ({ hz: l.hz, x: position(axis, l.hz) })).filter(l => l.x >= 0 && l.x <= 1).map(l => (
              <div key={l.hz} class="absolute pointer-events-none inset-y-0 border-l border-dotted border-warn" style={{ left: l.x * 100 + '%' }}>
                <span class={'absolute top-1 px-1 whitespace-nowrap text-[10px] text-warn bg-panel/80 ' + (l.x > 0.5 ? 'right-0.5' : 'left-0.5')}>Eigenstörung (Takt)</span>
              </div>
            ))}
          </div>
          <div class="relative h-7 flex items-center font-mono">
            <span class="absolute right-full pr-1.5">MHz</span>
            {ticks.map(t => <span key={t.label} class="absolute -translate-x-1/2"
              style={{ left: 'clamp(20px,' + t.x * 100 + '%,calc(100% - 25px))' }}>{t.label}</span>)}
          </div>
          <canvas ref={waterfall} height={340} class="block w-full h-[340px] bg-[#050c1a]" aria-label="Wasserfall, neueste Zeile oben" />
          {zoom < 2 && <><div class="absolute pointer-events-none inset-y-0 left-0 bg-muted/10 border-r border-dashed border-muted/50" style={{ width: edge(0.25) }} />
          <div class="absolute pointer-events-none inset-y-0 right-0 bg-muted/10 border-l border-dashed border-muted/50" style={{ left: edge(0.75) }} /></>}
          <div class="absolute pointer-events-none inset-y-0 left-1/2 border-l border-accent/40" />
          {cursor && <div class="absolute pointer-events-none inset-y-0 border-l border-dashed border-accent" style={{ left: cursor.fraction * 100 + '%' }} />}
        </div>
      </div>
      <div class="flex flex-wrap justify-between gap-2 mt-2 pl-11">
        <span>Neueste Zeile oben</span>
        <span class="inline-flex items-center gap-1">{scale.floor}
          <span class="h-2 w-16 sm:w-28 rounded" style={{ background: gradient }} />{scale.floor + scale.range} dBFS</span>
      </div>
    </div>
  )
}
