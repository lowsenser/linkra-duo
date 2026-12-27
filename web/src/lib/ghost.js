// Knister, the ghost on the overview page: one mood from the real state of the gateway.
// Pure logic (tests/ghost.test.js); the figure is in components/Ghost.jsx.
// Rule: every mood has a reason that can be shown. When in doubt he stays calm
// instead of claiming something the data does not support.
import { fmtDuration, isWmbus } from './format.js'

export const MISSING_MS = 3 * 3600e3        // a sensor silent for this long is missed
export const FORGET_MS = 24 * 3600e3        // without released devices: saved ones silent for longer are ignored
export const QUIET_MS = 10 * 60e3
export const NEW_MS = 2 * 60e3
export const SOMFY_MS = 20e3
export const GREET_MS = 4e3
export const NOISE_DB = 8                   // learned squelch (0..12 dB) from which he covers his ears
export const NOISE_HOLD_MS = 60e3           // the squelch is kept per profile: bridge the rotation

const PERIODIC = /^(temperature|humidity|moisture|rain|wind|pressure|light|uv)/
const isPeriodic = (d) => Object.entries(d.last || {}).some(([k, v]) => typeof v === 'number' && PERIODIC.test(k))
const isSomfy = (d) => String(d.model).startsWith('Somfy')
// sun/wind sensors of Somfy send on their own; only real key presses count
const isKey = (d) => /^(My|Up|Down)\b/.test(d.last?.control || '')

export const nameOf = (d) => d.devId != null && d.devId !== '' ? `${d.model} #${d.devId}` : d.model
const age = (ms) => ms < 86400e3 ? fmtDuration(Math.floor(ms / 60000) * 60).replace(/ 0s$/, '').replace('h', ' h').replace('m', ' min')
  : `${Math.floor(ms / 86400e3)} Tag${ms < 2 * 86400e3 ? '' : 'en'}`

/**
 * His friends: the devices released for MQTT. That is a deliberate choice, while new
 * devices (also a neighbour's) are saved automatically. Nothing released: all saved ones.
 */
export function friendsOf(devices) {
  const saved = devices.filter(d => d.persisted && d.decoded && !isWmbus(d))
  const chosen = saved.filter(d => d.mqttEnabled)
  return { list: chosen.length ? chosen : saved, chosen: chosen.length > 0 }
}

/** Highest learned squelch now, or null: { band, db } */
export function noiseOf(modules) {
  let top = null
  for (const m of modules || []) {
    const db = m.rmt?.squelchDb ?? 0
    if (db >= NOISE_DB && (!top || db > top.db)) top = { band: m.band, db }
  }
  return top
}

/**
 * @param s.online   gateway answers
 * @param s.ready    first status received
 * @param s.dbReady  saved devices are loaded and up to date
 * @param s.devices  device records of the store
 * @param s.noise    result of noiseOf(), held for NOISE_HOLD_MS by the caller
 * @returns {{mood:string, title:string, say:string, why:string, key?:string}}
 */
export function ghostMood({ online, ready, dbReady, devices, noise }, now = Date.now()) {
  if (!online) return { mood: 'getrennt', title: 'Verbindung verloren', say: 'Hallo? Ich kann das Duo gerade nicht erreichen.', why: 'Das Gerät antwortet nicht. Alle angezeigten Werte können veraltet sein.' }
  if (!ready) return { mood: 'getrennt', title: 'Verbinde', say: 'Moment, ich suche das Duo.', why: 'Noch keine Antwort vom Gerät.' }

  const { list, chosen } = friendsOf(devices)
  const since = (d) => now - d.lastSeen
  const periodic = list.filter(isPeriodic)
  const known = periodic.filter(d => d.lastSeen)
  const missing = !dbReady ? [] : known.filter(d => since(d) >= MISSING_MS && (chosen || since(d) < FORGET_MS))
    .sort((a, b) => b.lastSeen - a.lastSeen)
  if (missing.length) {
    const d = missing[0], n = missing.length - 1
    return {
      mood: 'vermisst', title: 'Einer fehlt', key: d.key,
      say: `Ich vermisse ${nameOf(d)} seit ${age(since(d))}${n ? ` und ${n === 1 ? 'einen weiteren' : `${n} weitere`}` : ''}.`,
      why: `Kein Telegramm seit mehr als ${MISSING_MS / 3600e3} Stunden. Mögliche Gründe: Batterie leer, Standort oder Empfang.`,
    }
  }
  if (noise) return { mood: 'rauschen', title: 'Zu viel Rauschen', say: `Auf ${noise.band} MHz ist es laut. Ich verstehe nicht alles.`, why: `Viele Signale lassen sich nicht entschlüsseln. Die Rauschsperre steht auf +${noise.db} dB, schwache Sensoren können fehlen.` }

  const low = list.find(d => d.last?.battery_ok != null && !d.last.battery_ok)
  if (low) return { mood: 'batterie', title: 'Batterie wird schwach', key: low.key, say: `${nameOf(low)} geht langsam das Licht aus.`, why: 'Der Sensor meldet eine schwache Batterie.' }

  const heard = (d, ms) => d.lastSeen && since(d) < ms && d.sessionCount > 0
  const somfy = devices.find(d => d.persisted && isSomfy(d) && isKey(d) && heard(d, SOMFY_MS))
  if (somfy) return { mood: 'markise', title: 'Somfy-Taste gedrückt', key: somfy.key, say: 'Da hat jemand die Somfy-Fernbedienung gedrückt.', why: `Taste „${somfy.last.control.replace(/ \(\d+\)$/, '')}“. Ob sich etwas bewegt hat, kann ich nicht sehen.` }

  const fresh = !dbReady ? null : devices.find(d => d.persisted && d.decoded && !isWmbus(d) && !d.firstSeenVague && d.firstSeen && now - d.firstSeen < NEW_MS)
  if (fresh) return { mood: 'neu', title: 'Jemand Neues', key: fresh.key, say: `Oh, ${nameOf(fresh)} kenne ich noch nicht.`, why: 'Das Gerät wurde gerade neu gespeichert.' }

  const guest = list.filter(d => isPeriodic(d) && heard(d, GREET_MS)).sort((a, b) => b.lastSeen - a.lastSeen)[0]
  if (guest) {
    const v = (guest.meas || []).filter(m => PERIODIC.test(m.k)).slice(0, 2).map(m => m.value).join(', ')
    return { mood: 'gruss', title: 'Ein Bekannter meldet sich', key: guest.key, say: `Ah, ${nameOf(guest)}${v ? `: ${v}` : ''}.`, why: 'Telegramm gerade empfangen.' }
  }

  if (!dbReady) return { mood: 'ruhig', title: 'Ich sehe mich um', say: 'Ich schaue nach, wer alles da ist.', why: 'Die gespeicherten Geräte werden geladen.' }
  const last = devices.reduce((t, d) => d.decoded && d.lastSeen > t ? d.lastSeen : t, 0)
  if (last && now - last >= QUIET_MS) return { mood: 'schlaf', title: 'Ruhe im Äther', say: 'Zzz … ich höre trotzdem hin.', why: `Seit ${age(now - last)} kam kein Telegramm.` }

  const here = known.filter(d => since(d) < MISSING_MS).length
  const many = (n) => n === 1 ? 'Ein Sensor ist' : `${n} Sensoren sind`
  return {
    mood: 'ruhig', title: 'Alles in Ordnung',
    say: !here ? 'Ich höre zu.' : here === periodic.length && here > 1 ? `Alle ${here} Sensoren sind da. Ich höre zu.` : `${many(here)} da. Ich höre zu.`,
    why: !here ? 'Noch kein gespeicherter Sensor gehört.' : here < periodic.length ? `${periodic.length - here} weitere habe ich länger oder seit dem Neustart nicht gehört.`
      : chosen ? 'Ich achte auf die Geräte, die du für MQTT freigegeben hast.' : 'Ich achte auf alle gespeicherten Sensoren.',
  }
}
