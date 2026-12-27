import { useEffect, useRef, useState } from 'preact/hooks'
import { Play, Square, Pause, Trash2, Minus, Plus, TriangleAlert } from 'lucide-preact'
import { Card, PageHead, Chip, Segmented, Toggle } from '../components/ui'
import { SpectrumPlot } from '../components/SpectrumPlot'
import { FFT_SIZES, ROW_RATES, ZOOMS, decimal, followScale, parseMHz, spanFor, tuneMHz } from '../lib/spectrum'
import { createSpectrumSession } from '../lib/spectrumSession'

const PRESETS = [['433', '433,92'], ['433', '434,42'], ['868', '868,30'], ['868', '868,95'], ['868', '869,525']]
const LABELS = { off: 'Gestoppt', starting: 'Stimmt ab …', running: 'Läuft', stopping: 'Stoppt …', error: 'Fehler' }

function Select({ label, value, options, onChange, format = decimal, wide = false }) {
  return (
    <label class={`block min-w-0 sm:col-span-3 xl:col-span-1 ${wide ? 'col-span-3' : 'col-span-2'}`}>
      <span class="label">{label}</span>
      <select class="input w-full mt-1 px-2 num" value={value} onChange={e => onChange(Number(e.currentTarget.value))}>
        {options.map(v => <option key={v} value={v}>{format(v)}</option>)}
      </select>
    </label>
  )
}

function ScaleInput({ label, value, min, max, change }) {
  return (
    <label class="flex items-center gap-1.5 text-xs text-muted">
      {label}
      <input class="input w-[76px] px-2 num" type="number" value={value} min={min} max={max}
        onInput={e => { if (e.target.value && e.target.validity.valid) change(e.target.valueAsNumber) }}
        onBlur={e => { e.target.value = value }} />
    </label>
  )
}

export function Spectrum() {
  const session = useRef(), plot = useRef(), current = useRef(), frozen = useRef(false)
  const frequencyInput = useRef()
  const [config, setConfig] = useState(null)
  const [status, setStatus] = useState(null)
  const [state, setState] = useState('off')
  const [error, setError] = useState('')
  const [draft, setDraft] = useState(null)
  const [invalid, setInvalid] = useState(false)
  const [stepKHz, setStep] = useState(25)
  const [paused, setPaused] = useState(false)
  const [mode, setMode] = useState('peak')
  const [hold, setHold] = useState(false)
  const [scale, setScale] = useState({ floor: -70, range: 50 })
  const [auto, setAuto] = useState(true)
  const [zoom, setZoom] = useState(1)
  const [hasRows, setHasRows] = useState(false)

  function pause(value) {
    frozen.current = value
    setPaused(value)
  }

  function update(next) {
    current.current = next
    setConfig(next)
    setDraft(null)
    setInvalid(false)
  }

  useEffect(() => {
    function connect() {
      session.current = createSpectrumSession({
        onStatus(result, kind) {
          setStatus(result)
          if (kind === 'stop') return
          const { band, freqMHz, spanKHz, fft, rowsPerS } = result
          const next = { band, freqMHz, spanKHz, fft, rowsPerS }
          if (kind === 'status' && result.state === 'off' && !result.bands[band].available) {
            const other = band === '433' ? '868' : '433'
            if (result.bands[other].available) {
              next.band = other
              next.freqMHz = other === '433' ? 433.92 : 868.95
              next.spanKHz = spanFor(result.bands[other], spanKHz)
            }
          }
          if (kind === 'status') update(next)
          else {
            current.current = next
            setConfig(next)
          }
        },
        onState(value) {
          setState(value)
          if (value === 'off' || value === 'error') pause(false)
        },
        onRows(packet) {
          setStatus(prev => prev.coverage === packet.coverage ? prev : { ...prev, coverage: packet.coverage })
          if (frozen.current) return
          plot.current?.append(packet)
          setHasRows(true)
        },
        onGap(count) { setStatus(prev => ({ ...prev, lost: prev.lost + count })) },
        onError: setError,
      })
      visibility()
      session.current.load()
    }
    const visibility = () => session.current.setHidden(document.hidden)
    const close = () => session.current.close()
    const restore = e => { if (e.persisted) connect() }
    connect()
    document.addEventListener('visibilitychange', visibility)
    window.addEventListener('pagehide', close)
    window.addEventListener('pageshow', restore)
    return () => {
      document.removeEventListener('visibilitychange', visibility)
      window.removeEventListener('pagehide', close)
      window.removeEventListener('pageshow', restore)
      close()
    }
  }, [])

  // The automatic scale follows the signals until a value is entered by hand
  useEffect(() => {
    if (!auto || !hasRows) return
    const follow = () => { if (!frozen.current) setScale(prev => followScale(prev, plot.current?.auto())) }
    follow()
    const timer = setInterval(follow, 1000)
    return () => clearInterval(timer)
  }, [auto, hasRows, mode])

  function manual(patch) {
    setAuto(false)
    setScale({ ...scale, ...patch })
  }

  if (!config) return <PageHead sub={error || 'Lade Spektrumstatus …'} />
  const { bands } = status
  const { band, freqMHz, spanKHz, fft, rowsPerS } = config
  const limits = bands[band]
  const active = state === 'starting' || state === 'running'
  const stopping = state === 'stopping'

  function change(patch) {
    if (stopping) return
    const prev = current.current
    const next = { ...prev, ...patch }
    const target = bands[next.band]
    next.freqMHz = tuneMHz(next.freqMHz, target)
    next.spanKHz = spanFor(target, next.spanKHz)
    update(next)
    if (Object.keys(next).every(key => next[key] === prev[key])) return
    plot.current.reset()
    setHasRows(false)
    if (active) session.current.tune(next)
  }

  function step(direction) {
    const c = current.current
    change({ freqMHz: c.freqMHz + direction * (stepKHz || c.spanKHz / zoom / 2) / 1000 })
  }

  function applyFrequency() {
    const mhz = parseMHz(frequencyInput.current.value, limits)
    if (mhz == null) {
      setInvalid(true)
      return false
    }
    change({ freqMHz: mhz })
    return true
  }

  function start() {
    if (!applyFrequency()) return
    plot.current.reset()
    setHasRows(false)
    session.current.tune(current.current, true)
  }

  return (
    <>
      <PageHead sub={<span class="flex items-start gap-2">
        <TriangleAlert class="w-4 h-4 shrink-0 text-warn mt-0.5" />
        <span>Während der Messung empfängt das <b class="text-fg">{band}-MHz-Modul keine Telegramme</b>. {band === '868' ? 'Auch das 433-MHz-Modul ist durch die Einstrahlung so lange taub.' : 'Das 868-MHz-Modul empfängt weiter, aber schlechter.'}</span>
      </span>}>
        <button class={active || stopping ? 'btn-danger' : 'btn-primary'} disabled={stopping || (!active && !limits.available)}
          onClick={active ? () => session.current.stop() : start}>
          {active || stopping ? <Square class="w-4 h-4" /> : <Play class="w-4 h-4" />}{active || stopping ? 'Stopp' : 'Start'}
        </button>
        <button class="btn" aria-pressed={paused} disabled={!active} onClick={() => pause(!paused)}>
          <Pause class="w-4 h-4" />{paused ? 'Weiter' : 'Pause'}
        </button>
        <button class="btn" onClick={() => { plot.current.reset(true); setHasRows(false) }}>
          <Trash2 class="w-4 h-4" />Löschen
        </button>
      </PageHead>
      {paused && <p class="mb-3 text-xs text-warn">Anzeige eingefroren. Das Modul bleibt bis zum Stopp belegt.</p>}
      {!limits.available && <p class="mb-3 text-sm text-warn">Das gewählte Modul ist nicht verfügbar.</p>}
      {error && <p class="mb-3 text-sm text-bad" role="alert">{error}</p>}

      <Card body="p-3 sm:p-4 space-y-3">
        <fieldset disabled={stopping} class="min-w-0 grid grid-cols-6 xl:grid-cols-[1fr_2fr_1fr_1fr_1.2fr_0.8fr_0.8fr] gap-x-2 gap-y-2 items-end">
          <label class="col-span-3 sm:col-span-2 xl:col-span-1">
            <span class="label">Band</span>
            <select class="input w-full mt-1 px-2" value={band} onChange={e => {
              const b = e.currentTarget.value
              change({ band: b, freqMHz: b === '433' ? 433.92 : 868.95 })
            }}>
              {['433', '868'].map(b => <option key={b} value={b} disabled={!bands[b].available}>{b} MHz</option>)}
            </select>
          </label>
          <form onSubmit={e => { e.preventDefault(); applyFrequency() }} class="col-span-6 sm:col-span-4 xl:col-span-1 order-first sm:order-none">
            <label class="label" for="spectrum-mhz">Mitte (MHz)</label>
            <div class="flex items-center gap-1.5 mt-1">
              <button type="button" class="btn h-9 px-2" aria-label="Einen Schritt tiefer" onClick={() => step(-1)}><Minus class="w-4 h-4" /></button>
              <input ref={frequencyInput} id="spectrum-mhz" class="input min-w-0 w-full px-1 text-center font-mono text-base" inputMode="decimal"
                enterKeyHint="done" value={draft ?? decimal(freqMHz)} aria-invalid={invalid}
                onInput={e => { setDraft(e.target.value); setInvalid(false) }}
                onKeyDown={e => { if (e.key === 'Escape') { setDraft(null); setInvalid(false) } }} />
              <button type="button" class="btn h-9 px-2" aria-label="Einen Schritt höher" onClick={() => step(1)}><Plus class="w-4 h-4" /></button>
            </div>
          </form>
          <Select wide label="Schritt" value={stepKHz} options={[5, 25, 100, 0]} format={v => v ? v + ' kHz' : '½ Spanne'} onChange={setStep} />
          <Select label="Spanne (kHz)" value={spanKHz} options={limits.spansKHz} onChange={spanKHz => change({ spanKHz })} />
          <Select label="Auflösung" value={fft} options={FFT_SIZES} format={n => decimal(spanKHz * 1000 / n, 0) + ' Hz'} onChange={fft => change({ fft })} />
          <Select label="Zeilen/s" value={rowsPerS} options={ROW_RATES} onChange={rowsPerS => change({ rowsPerS })} />
          <Select wide label="Zoom" value={zoom} options={ZOOMS} format={z => z + '×'} onChange={setZoom} />
        </fieldset>
        {invalid && <p class="text-xs text-bad" role="alert">Bitte eine Frequenz von {decimal(limits.minMHz)} bis {decimal(limits.maxMHz)} MHz mit höchstens sechs Nachkommastellen eingeben.</p>}
        <div class="flex flex-wrap gap-1.5 items-center">
          <span class="text-xs text-muted mr-1">Schnellwahl (MHz)</span>
          {PRESETS.map(([b, text]) => {
            const mhz = parseMHz(text, bands[b])
            return <button key={text} class="btn btn-sm num aria-pressed:border-accent aria-pressed:text-accent"
              disabled={stopping || !bands[b].available || mhz == null} aria-pressed={mhz === freqMHz}
              onClick={() => change({ band: b, freqMHz: mhz })}>{text}</button>
          })}
          <span class="ml-auto" role="status">
            <Chip tone={paused ? 'warn' : active ? 'ok' : 'muted'}>{paused ? 'Pausiert' : LABELS[state]}</Chip>
          </span>
        </div>

        <SpectrumPlot plot={plot} config={config} zoom={zoom} scale={scale} mode={mode} hold={hold}
          step={step} center={freqMHz => change({ freqMHz })} />

        <div class="flex flex-wrap items-center gap-x-5 gap-y-2 border-t border-line pt-3">
          <Segmented label="Kurve und Wasserfall" options={[['mean', 'Mittel'], ['peak', 'Spitze']]} value={mode} onChange={setMode} />
          <div class="flex items-center gap-2 text-xs"><Toggle label="Max-Hold" checked={hold} onChange={setHold} />
            <span class={hold ? 'text-warn' : 'text-muted'}>Max-Hold</span>
          </div>
          <div class="flex flex-wrap items-center gap-2">
            <ScaleInput label="Boden (dBFS)" value={scale.floor} min={-120} max={0} change={floor => manual({ floor })} />
            <ScaleInput label="Bereich (dB)" value={scale.range} min={5} max={128} change={range => manual({ range })} />
            <Toggle label="Auto-Skala" checked={auto} onChange={setAuto} /><span class="text-xs text-muted">Auto-Skala</span>
          </div>
        </div>
        <div class="text-xs text-muted space-y-1">
          <p>Klick zentriert die Frequenz. Danach ändern Mausrad und Pfeiltasten sie schrittweise.</p>
          <p>Nur die mittlere Hälfte der Spanne ist voll empfindlich. Pegel in dBFS sind nicht auf dBm kalibriert.</p>
          {active && <p class="num">Zeitabdeckung {decimal(status.coverage * 100, 0)} % · {status.lost} verlorene Zeilen</p>}
        </div>
      </Card>
    </>
  )
}
