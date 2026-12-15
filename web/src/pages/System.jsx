import { useEffect, useState } from 'preact/hooks'
import { Cpu, Wifi, HardDrive, Power, Upload, AlertTriangle, MemoryStick } from 'lucide-preact'
import { Card, PageHead, KV, Progress, Chip } from '../components/ui'
import { sys, wifi, api, act, toast } from '../lib/store'
import { fmtBytes, fmtDuration } from '../lib/format'

const RESET = { poweron: 'Einschalten', sw: 'Software-Neustart', panic: 'Absturz (Panic)', int_wdt: 'Interrupt-Watchdog', task_wdt: 'Task-Watchdog', wdt: 'Watchdog', brownout: 'Unterspannung', ext: 'Externer Reset', deepsleep: 'Deep Sleep', other: 'USB/JTAG-Reset', unknown: 'unbekannt' }

export function SystemPage() {
  const s = sys.value, w = wifi.value
  const [files, setFiles] = useState(null)
  const [busy, setBusy] = useState(null)
  const loadFiles = () => api('/api/fs/list').then(setFiles).catch(() => { })
  useEffect(() => { loadFiles() }, [])

  const reboot = () => confirm('Gateway jetzt neu starten?') && act(api('/api/reboot', { method: 'POST' }), 'Neustart ausgelöst')
  const wifiReset = () => confirm('Gespeicherte WLAN-Zugangsdaten löschen und neu starten? Das Gerät startet danach im Einrichtungsmodus.') && act(api('/api/config/reset', { method: 'POST' }), 'WLAN-Konfiguration gelöscht')

  const uploadFw = async (file) => {
    if (!file) return
    if (!confirm(`Firmware „${file.name}“ (${fmtBytes(file.size)}) flashen? Das Gerät startet danach neu.`)) return
    setBusy('Firmware wird übertragen …')
    try {
      const img = new Uint8Array(await file.arrayBuffer())
      if (img[0] !== 0xE9) throw new Error('Das ist keine ESP32-Firmware (firmware.bin).')
      let st
      try {
        st = await api('/api/ota/begin', { json: { size: img.length }, timeoutMs: 15000 })
      } catch (e) {
        if (e.status !== 404) throw e
        // firmware before 0.8.1: one request (no resume)
        const fd = new FormData(); fd.append('firmware', file, file.name)
        await api('/api/ota', { method: 'POST', body: fd, timeoutMs: 180000 })
        toast('Firmware übertragen, Neustart …', 'ok')
        return
      }
      // chunks (size from the device); a broken connection repeats only the chunk in flight
      const chunk = st.chunkMax || 32768
      let off = st.offset || 0, fails = 0
      while (off < img.length) {
        try {
          st = await api(`/api/ota/chunk?offset=${off}`, {
            method: 'POST', body: img.slice(off, off + chunk), headers: { 'Content-Type': 'application/octet-stream' }, timeoutMs: 30000,
          })
          off = st.offset
          fails = 0
        } catch (e) {
          if (++fails > 15) throw e
          await new Promise(r => setTimeout(r, Math.min(2000 * fails, 10000)))
          try {
            st = await api('/api/ota/status', { timeoutMs: 8000 })
            if (!st.active) st = await api('/api/ota/begin', { json: { size: img.length }, timeoutMs: 15000 })
            off = st.offset
          } catch { }
        }
        setBusy(`Firmware wird übertragen … ${Math.floor(off * 100 / img.length)} %`)
      }
      setBusy('Firmware wird geprüft …')
      await api('/api/ota/finish', { method: 'POST', timeoutMs: 60000 })
      toast('Firmware übertragen und geprüft, Neustart …', 'ok')
    } catch (e) {
      toast(e.message, 'bad')
    } finally {
      setBusy(null)
    }
  }

  return (
    <>
      <PageHead title="System" sub="Hardware, Speicher, Netzwerk und Wartung">
        <button class="btn" onClick={reboot}><Power class="w-4 h-4" />Neustart</button>
      </PageHead>

      <div class="grid lg:grid-cols-3 gap-3 mb-3">
        <Card title="Firmware & Chip" icon={Cpu}>
          <KV rows={[
            ['Firmware', s?.version], ['Build', s?.build], ['ESP-IDF', s?.idf],
            ['Chip', s && `${s.chip} rev ${s.chip_rev} · ${s.cores} Kerne · ${s.cpu_mhz} MHz`],
            ['Chiptemperatur', s?.temp_c != null ? `${s.temp_c.toFixed(1)} °C` : null],
            ['Laufzeit', fmtDuration(s?.uptime)],
            ['Letzter Reset', s && (RESET[s.reset_reason] || s.reset_reason), s?.reset_reason === 'panic' || s?.reset_reason?.includes('wdt') ? 'text-bad' : ''],
          ]} />
        </Card>
        <Card title="Speicher" icon={MemoryStick}>
          {s && <>
            <MemRow label="Interner Heap" used={s.heap_total - s.free_heap} total={s.heap_total} />
            <div class="text-xs text-muted mb-3 num">Minimum seit Start {fmtBytes(s.min_heap)} · größter Block {fmtBytes(s.max_alloc)}</div>
            <MemRow label="PSRAM" used={s.psram_total - s.psram_free} total={s.psram_total} />
            <MemRow label={`Flash (App-Partition ${s.partition})`} used={s.sketch_size} total={s.partition_size || s.flash_size} />
            <MemRow label="LittleFS" used={s.fs_used} total={s.fs_total} />
            <KV rows={[['Flash gesamt', fmtBytes(s.flash_size)], ['Laufende Partition', s.partition]]} />
          </>}
        </Card>
        <Card title="Netzwerk" icon={Wifi}>
          <KV rows={[
            ['Status', w?.connected ? <Chip tone="ok">verbunden</Chip> : <Chip tone="bad">{w?.mode || '—'}</Chip>],
            ['SSID', w?.ssid], ['IP-Adresse', w?.ip], ['Gateway', w?.gateway], ['DNS', w?.dns], ['Subnetz', w?.subnet],
            ['Signal', w?.rssi != null && `${w.rssi} dBm · Kanal ${w.channel}`, w?.rssi < -80 ? 'text-warn' : ''],
            ['BSSID', w?.bssid], ['MAC', w?.mac], ['Hostname', w?.hostname],
          ]} />
          <button class="btn-danger mt-3" onClick={wifiReset}>WLAN-Konfiguration zurücksetzen</button>
        </Card>
      </div>

      <div class="grid lg:grid-cols-2 gap-3">
        <Card title="Firmware-Update (OTA)" icon={Upload}>
          {s && !s.ota_possible ? (
            <div class="flex gap-3 text-[13px]">
              <AlertTriangle class="w-5 h-5 text-warn shrink-0" />
              <div>
                <div class="font-medium">OTA mit der aktuellen Partitionstabelle nicht möglich.</div>
                <div class="text-muted mt-1">Die 16-MB-Tabelle hat nur eine <span class="font-mono">factory</span>-Partition und keine OTA-Slots. Firmware per USB flashen oder eine Tabelle mit <span class="font-mono">ota_0/ota_1</span> einspielen (einmalig per USB).</div>
              </div>
            </div>
          ) : (
            <label class="block border-2 border-dashed border-line rounded-xl p-6 text-center cursor-pointer hover:border-accent">
              <input type="file" accept=".bin" class="sr-only" disabled={!!busy} onChange={e => uploadFw(e.target.files[0])} />
              <Upload class="w-6 h-6 mx-auto mb-2 text-accent" /><div class="font-medium">firmware.bin wählen</div>
            </label>
          )}
          {busy && <div class="text-xs text-accent mt-2">{busy}</div>}
        </Card>
        <Card title="Dateisystem" icon={HardDrive}>
          <div class="text-[12.5px] text-muted mb-3">Die Weboberfläche ist Teil der Firmware (Build <span class="font-mono">{s?.ui_build || '—'}</span>) und wird mit jedem Firmware-Update erneuert. Im Dateisystem liegen nur Gerätedatenbank und Einstellungen.</div>
          <div class="max-h-48 overflow-auto">
            <table class="tbl"><tbody>
              {(files?.files || []).map(f => <tr key={f.path}><td class="font-mono text-xs">{f.path}</td><td class="text-right num text-xs">{fmtBytes(f.size)}</td></tr>)}
            </tbody></table>
          </div>
        </Card>
      </div>
    </>
  )
}

const MemRow = ({ label, used, total }) => (
  <div class="mb-3">
    <div class="flex justify-between text-[13px] mb-1"><span class="text-muted">{label}</span><span class="num">{fmtBytes(used)} / {fmtBytes(total)}</span></div>
    <Progress value={used} max={total} tone={used / total > 0.85 ? 'bg-warn' : 'bg-accent'} />
  </div>
)
