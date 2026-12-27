import test from 'node:test'
import assert from 'node:assert/strict'
import { ghostMood, noiseOf, friendsOf } from '../src/lib/ghost.js'

const NOW = 1_800_000_000_000, MIN = 60e3, H = 3600e3
const dev = (o = {}) => ({
  key: `${o.model || 'Nexus-TH'}_${o.devId ?? 1}`, model: 'Nexus-TH', devId: 1, decoded: true, persisted: true, mqttEnabled: false,
  firstSeen: NOW - 90 * 24 * H, lastSeen: NOW - MIN, sessionCount: 3, last: { temperature_C: 21.4, battery_ok: 1 },
  meas: [{ k: 'temperature_C', value: '21.4 °C' }], ...o,
})
const mood = (devices, o = {}) => ghostMood({ online: true, ready: true, dbReady: true, noise: null, devices, ...o }, NOW)

test('ghost: calm when every sensor was heard, nothing claimed without data', () => {
  const r = mood([dev(), dev({ devId: 2 })])
  assert.equal(r.mood, 'ruhig'); assert.match(r.say, /Alle 2/)
  assert.equal(mood([]).say, 'Ich höre zu.')
  const u = mood([dev(), dev({ devId: 2, lastSeen: null })])
  assert.equal(u.mood, 'ruhig'); assert.doesNotMatch(u.say, /Alle/)
})
test('ghost: missing after 3 h, names the latest loss, counts the others', () => {
  assert.notEqual(mood([dev({ lastSeen: NOW - 3 * H + 1000 })]).mood, 'vermisst')
  const r = mood([dev({ lastSeen: NOW - 5 * H }), dev({ devId: 2, lastSeen: NOW - 3 * H - 12 * MIN })])
  assert.equal(r.mood, 'vermisst'); assert.equal(r.key, 'Nexus-TH_2')
  assert.equal(r.say, 'Ich vermisse Nexus-TH #2 seit 3 h 12 min und einen weiteren.')
})
test('ghost: missing needs an up-to-date device list', () => {
  assert.equal(mood([dev({ lastSeen: NOW - 5 * H })], { dbReady: false }).mood, 'ruhig')
})
test('ghost: released devices are his friends, others do not worry him', () => {
  const own = dev({ mqttEnabled: true }), foreign = dev({ devId: 9, lastSeen: NOW - 5 * H, last: { temperature_C: 1, battery_ok: 0 } })
  assert.equal(friendsOf([own, foreign]).list.length, 1)
  assert.equal(mood([own, foreign]).mood, 'ruhig')
  const gone = { ...own, lastSeen: NOW - 50 * H }
  assert.match(mood([gone]).say, /seit 2 Tagen/)
  const old = mood([dev(), dev({ devId: 3, lastSeen: NOW - 50 * H })])   // nothing released: forgotten after a day
  assert.equal(old.mood, 'ruhig'); assert.doesNotMatch(old.say, /Alle/)
})
test('ghost: remotes and meters are never missed', () => {
  assert.equal(mood([dev(), dev({ model: 'Somfy-RTS', last: { control: 'Up (2)' }, lastSeen: NOW - 9 * H }), dev({ model: 'wMBus-X', lastSeen: NOW - 9 * H })]).mood, 'ruhig')
})
test('ghost: battery, somfy key, new device, greeting, sleep', () => {
  assert.equal(mood([dev({ last: { temperature_C: 1, battery_ok: 0 } })]).mood, 'batterie')
  const s = (control) => dev({ model: 'Somfy-RTS', last: { control }, lastSeen: NOW - 2000 })
  assert.equal(mood([dev(), s('Down (4)')]).mood, 'markise')
  assert.match(mood([s('Down (4)')]).why, /„Down“/)
  assert.equal(mood([dev(), s('Sun + Flag (9)')]).mood, 'ruhig')
  assert.equal(mood([dev(), { ...s('Up (2)'), persisted: false }]).mood, 'ruhig')
  assert.equal(mood([dev({ firstSeen: NOW - MIN })]).mood, 'neu')
  assert.equal(mood([dev({ firstSeen: NOW - MIN, firstSeenVague: true })]).mood, 'ruhig')
  assert.equal(mood([dev({ firstSeen: NOW - MIN })], { dbReady: false }).mood, 'ruhig')
  assert.match(mood([dev({ lastSeen: NOW - 1000 })]).say, /21\.4 °C/)
  assert.equal(mood([dev({ lastSeen: NOW - 1000, sessionCount: 0 })]).mood, 'ruhig')
  assert.equal(mood([dev({ lastSeen: NOW - 11 * MIN })]).mood, 'schlaf')
})
test('ghost: noise from the learned squelch, highest band wins', () => {
  assert.equal(noiseOf([{ band: '433', rmt: { squelchDb: 7 } }, { band: '868' }]), null)
  assert.deepEqual(noiseOf([{ band: '433', rmt: { squelchDb: 8 } }, { band: '868', rmt: { squelchDb: 12 } }]), { band: '868', db: 12 })
})
test('ghost: order of importance', () => {
  const all = [dev({ mqttEnabled: true, lastSeen: NOW - 4 * H }), dev({ devId: 2, mqttEnabled: true, last: { temperature_C: 1, battery_ok: 0 }, lastSeen: NOW - 1000 })]
  const noise = { band: '433', db: 10 }
  assert.equal(mood(all, { noise, online: false }).mood, 'getrennt')
  assert.equal(mood(all, { noise }).mood, 'vermisst')
  assert.equal(mood(all.slice(1), { noise }).mood, 'rauschen')
  assert.equal(mood(all.slice(1)).mood, 'batterie')
})
