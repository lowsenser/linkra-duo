import { useEffect, useMemo, useRef, useState } from 'preact/hooks'
import '../styles/ghost.css'
import { online, rf, deviceList, dbReady } from '../lib/store'
import { ghostMood, noiseOf, NOISE_HOLD_MS } from '../lib/ghost'
import { ghostSvg } from '../lib/ghostfigure'
import { go } from '../lib/router'

// The markup is built from constants; names and values from devices are rendered as text below.
function Figure({ mood }) {
  const html = useMemo(() => ({ __html: ghostSvg(mood) }), [mood])
  return <div class="gh-pic" data-mood={mood} aria-hidden="true" dangerouslySetInnerHTML={html} />
}

export function GhostCard() {
  const [now, setNow] = useState(Date.now())
  const held = useRef({ at: 0, noise: null })
  useEffect(() => {
    const t = setInterval(() => { if (!document.hidden) setNow(Date.now()) }, 1000)
    return () => clearInterval(t)
  }, [])

  const noise = noiseOf(rf.value?.modules)
  if (noise) held.current = { at: now, noise }
  const g = ghostMood({
    online: online.value, ready: !!rf.value, dbReady: dbReady.value, devices: deviceList.value,
    noise: now - held.current.at < NOISE_HOLD_MS ? held.current.noise : null,
  }, Math.max(now, Date.now()))

  return (
    <section class="card p-3 flex items-center gap-4" aria-label="Knister: Zustand des Duo">
      <Figure mood={g.mood} />
      <div class="min-w-0 flex-1">
        <div class="text-[12px] text-muted"><span class="font-semibold text-fg">Knister</span> · {g.title}</div>
        <p class="mt-0.5 text-[16px] sm:text-[18px] leading-snug font-semibold break-words">{g.say}</p>
        <p class="mt-1.5 text-[12.5px] text-muted max-w-2xl">{g.why}</p>
        {g.key && g.mood !== 'gruss' && <button class="link-btn mt-2 -ml-1" onClick={() => go('devices', g.key)}>Gerät ansehen</button>}
      </div>
    </section>
  )
}
