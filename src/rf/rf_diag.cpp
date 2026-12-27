#include "rf_diag.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>

#include "../core/supervisor.h"
#include "rf_hunt.h"
#include "rf_manager.h"
#include "rtl_433_decoder.h"

extern "C" volatile uint32_t linkra_gate_skipped, linkra_gate_run;   // r_api.c width gate

// ---- 868 receive trace ------------------------------------------------------
struct Trace868 { uint32_t ms; uint32_t durUs; uint16_t pulses; int8_t rssi, thr, noise; char kind; char tag[18]; };
static Trace868* trace868 = nullptr;
static volatile uint32_t trace868Head = 0;
static const uint32_t TRACE868_N = 1024;

void rfTrace868(char kind, uint32_t durUs, uint16_t pulses, int rssi, int thr, int noise, const char* tag) {
    if (!trace868) {
        trace868 = (Trace868*)heap_caps_calloc(TRACE868_N, sizeof(Trace868), MALLOC_CAP_SPIRAM);
        if (!trace868) return;
    }
    Trace868& t = trace868[trace868Head % TRACE868_N];
    t.ms = millis(); t.durUs = durUs; t.pulses = pulses; t.rssi = rssi; t.thr = thr; t.noise = noise; t.kind = kind;
    strncpy(t.tag, tag ? tag : "", sizeof t.tag - 1);
    t.tag[sizeof t.tag - 1] = 0;
    trace868Head++;
}

String getTrace868(uint32_t sinceMs) {
    String out;
    out.reserve(32768);
    out += "t_ms;kind;dur_us;pulses;rssi;thr;noise;tag\n";
    if (!trace868) return out;
    const uint32_t head = trace868Head, start = head > TRACE868_N ? head - TRACE868_N : 0;
    char line[96];
    for (uint32_t i = start; i < head; i++) {
        const Trace868& t = trace868[i % TRACE868_N];
        if (t.ms < sinceMs) continue;
        snprintf(line, sizeof line, "%lu;%c;%lu;%u;%d;%d;%d;%s\n", (unsigned long)t.ms, t.kind, (unsigned long)t.durUs,
                 t.pulses, t.rssi, t.thr, t.noise, t.tag);
        out += line;
    }
    return out;
}

// ---- status JSON (/api/rf/overview, /api/rf/profiles) ------------------------
static const char* modName(RxMod m) { return m == RxMod::OOK ? "OOK" : m == RxMod::WMBUS ? "wM-Bus" : "FSK"; }

String RFManager::getRxProfilesJSON() {
    JsonDocument doc;
    doc["rotation"] = sched_.rotation();
    doc["uptimeMs"] = millis();
    Supervisor::fillJson(doc["health"].to<JsonObject>());
    doc["pipeDrops"] = pipe_.stats.drops;
    JsonArray mods = doc["modules"].to<JsonArray>();
    for (int m = 0; m < 2; m++) {
        const bool is868 = m == 1;
        Cc1101Radio& radio = radios_[m];
        PulseCapture& cap = caps_[m];
        const PulseCapture::Stats& cs = cap.stats();
        JsonObject o = mods.add<JsonObject>();
        o["band"] = is868 ? "868" : "433";
        o["ok"] = radio.ok();
        o["freqMHz"] = radio.frequency();
        o["sensitivity"] = cap.sensitivity();
        o["rssi"] = (int)cap.rssi;
        o["noiseFloor"] = cap.noiseFloor();
        o["threshold"] = cap.threshold();
        o["receiving"] = cap.receiving();
        o["rawSignals"] = cs.frames;
        o["ignored"] = cs.tooShort + cs.belowLevel - cs.softPass;
        o["decoded"] = pipe_.stats.decoded[m];
        o["queueDrops"] = is868 ? linkraQueueDrops868 : linkraQueueDrops433;
        o["queueHigh"] = linkraQueueHigh[m];
        o["forcedEnds"] = cs.aborted;
        o["isrEdges"] = cs.symbols;
        o["capture"] = "rmt";
        JsonObject rm = o["rmt"].to<JsonObject>();
        rm["frames"] = cs.frames; rm["accepted"] = cs.accepted; rm["tooShort"] = cs.tooShort;
        rm["belowLevel"] = cs.belowLevel; rm["softPass"] = cs.softPass; rm["aborted"] = cs.aborted;
        rm["overflow"] = cs.overflow; rm["rearms"] = cs.rearms; rm["symbols"] = cs.symbols;
        rm["lastPulses"] = cs.lastPulses; rm["lastPeak"] = cs.lastPeak; rm["maxLoopUs"] = cs.maxLoopUs;
        rm["armDelayMaxUs"] = cs.armDelayMaxUs;
        rm["levelGate"] = cap.params().levelGate; rm["idleUs"] = cap.params().idleUs;
        rm["squelchDb"] = cap.squelchDb();
        JsonArray dec = o["decoder"].to<JsonArray>();
        for (int b = 0; b < 3; b++) {
            JsonObject d = dec.add<JsonObject>();
            d["n"] = linkraDecN[m][b];
            d["avgUs"] = linkraDecN[m][b] ? linkraDecUs[m][b] / linkraDecN[m][b] : 0;
            d["maxUs"] = linkraDecMax[m][b];
        }
        o["undecoded"] = linkraUnparsed.count[m];
        o["regErrors"] = radio.regErrors;
        if (radio.regErrorLast[0]) o["regErrorLast"] = radio.regErrorLast;
        if (is868) {
            const WmbusRadio::Stats& ws = wmbus_.stats;
            const WmbusRadio::ErrStats& we = wmbus_.err;
            JsonObject w = o["wmbus"].to<JsonObject>();
            w["active"] = wmbus_.active(); w["syncs"] = ws.syncs; w["ok"] = ws.ok;
            w["bad"] = ws.bad; w["overflow"] = ws.overflow; w["lastError"] = ws.lastError;
            JsonObject e = w["errors"].to<JsonObject>();
            e["start"] = we.start;
            static const char* const kMode[3] = {"T1", "C1A", "C1B"};
            static const char* const kKind[6] = {"none", "start", "incomplete", "symbol", "crc", "length"};
            for (int i = 0; i < 3; i++) {
                JsonObject mo = e[kMode[i]].to<JsonObject>();
                for (int k = 2; k < 6; k++) mo[kKind[k]] = we.kind[i][k];
            }
            JsonArray cb = e["crcBlock"].to<JsonArray>();
            for (uint32_t v : we.crcBlock) cb.add(v);
            for (int i = 0; i < 2; i++) {
                JsonObject a = e[i ? "bad" : "ok"].to<JsonObject>();
                const uint32_t n = we.n[i];
                a["count"] = n;
                if (n) {
                    a["rssi"] = (float)we.rssiSum[i] / n;
                    a["lqi"] = (float)we.lqiSum[i] / n;
                    a["freqOffsetKHz"] = 1.587f * we.festSum[i] / n;
                }
            }
            w["chipVersion"] = ws.version; w["marcState"] = ws.marc; w["rxbytesRaw"] = ws.rxbytes;
            w["pktctrl0"] = ws.pktctrl0; w["mdmcfg2"] = ws.mdmcfg2; w["iocfg0"] = ws.iocfg0;
            w["isr"] = ws.isr; w["wakes"] = ws.wakes; w["maxFill"] = ws.maxFill;
            w["firstRx"] = ws.firstRx; w["latencyUs"] = ws.latencyUs;
            w["wakeUs"] = ws.wakeUs; w["spiUs"] = ws.spiUs; w["txnUs"] = radio.spiTxnUs;
            char regs[64];
            snprintf(regs, sizeof regs, "MDMCFG4=%02x MDMCFG3=%02x DEV=%02x FREQ=%02x%02x%02x", ws.mdmcfg4, ws.mdmcfg3,
                     ws.deviatn, ws.freq2, ws.freq1, ws.freq0);
            w["regs"] = regs;
        }
        const int a = sched_.active(m);
        o["profile"] = a >= 0 ? RX_PROFILES[a].id : nullptr;
        if (a >= 0) {
            const RxProfile ep = sched_.effective(a);
            o["modulation"] = modName(ep.mod);
            o["bitrateKbps"] = ep.bitrateKbps;
            o["bwKHz"] = ep.bwKHz;
            o["devKHz"] = ep.devKHz;
            char regs[64];
            snprintf(regs, sizeof regs, "AGC %02X/%02X/%02X FREND1 %02X FSCTRL1 %02X", ep.agc2, ep.agc1, ep.agc0,
                     ep.frend1, ep.fsctrl1);
            o["regs"] = regs;
            o["profileElapsedMs"] = millis() - sched_.profileStartMs(m);
            o["profileDwellMs"] = sched_.dwell(a);
        }
    }
    doc["gateRun"] = linkra_gate_run;
    doc["gateSkipped"] = linkra_gate_skipped;
    doc["implausibleDrops"] = pipe_.stats.implausible;
    doc["unconfirmedDrops"] = pipe_.stats.unconfirmed;
    doc["repeats"] = pipe_.stats.repeats;
    doc["implausibleLast"] = pipe_.stats.implausibleLast;
    doc["hunt"] = RfHunt::get().active();
    const int lent = spectrum_.owned();
    doc["spectrum"] = lent < 0 ? nullptr : lent ? "868" : "433";   // this module receives no telegrams now
    const int pinned = sched_.pinned();
    doc["pinned"] = pinned >= 0 ? RX_PROFILES[pinned].id : nullptr;
    doc["pinnedRemainingMs"] = sched_.pinnedRemainingMs();
    doc["active433"] = sched_.active(0) >= 0 ? RX_PROFILES[sched_.active(0)].id : nullptr;
    doc["active868"] = sched_.active(1) >= 0 ? RX_PROFILES[sched_.active(1)].id : nullptr;
    JsonArray arr = doc["profiles"].to<JsonArray>();
    const uint32_t now = millis();
    for (int i = 0; i < RX_PROFILE_COUNT; i++) {
        const RxProfile& p = RX_PROFILES[i];
        const ProfileScheduler::ProfileStats& s = sched_.stats(i);
        JsonObject o = arr.add<JsonObject>();
        o["id"] = p.id;
        o["band"] = p.is868 ? "868" : "433";
        o["modulation"] = modName(p.mod);
        o["freqMHz"] = p.freqMHz;
        o["bitrateKbps"] = p.bitrateKbps;
        o["bwKHz"] = p.bwKHz;
        o["dwellMs"] = sched_.dwell(i);
        o["home"] = p.home;
        o["note"] = p.note;
        const int m = p.is868 ? 1 : 0;
        uint32_t active = s.activeMs;
        if (sched_.active(m) == i) active += now - sched_.profileStartMs(m);
        o["visits"] = s.visits;
        o["activeMs"] = active;
        o["decodes"] = s.decodes;
        o["unparsed"] = s.unparsed;
        o["lastDecodeAgoS"] = s.lastDecodeMs ? (int32_t)((now - s.lastDecodeMs) / 1000) : -1;
    }
    String out;
    serializeJson(doc, out);
    return out;
}

// ---- register diagnostics (/api/rf/diag433, /api/rf/diag868) ----------------
static void radioDiag(JsonObject o, Cc1101Radio& r, PulseCapture& c) {
    o["ok"] = r.ok();
    o["freqMHz"] = r.frequency();
    o["rssi"] = (int)c.rssi;
    o["noiseFloor"] = c.noiseFloor();
    o["threshold"] = c.threshold();
    o["receiving"] = c.receiving();
    o["paused"] = c.paused();
    o["packetMode"] = (bool)c.packetMode;
    if (!r.ok() || !r.tryLock(pdMS_TO_TICKS(20))) return;   // never block the web task for long
    static const struct { uint8_t reg; const char* name; } kRegs[] = {
        {0x02, "IOCFG0"}, {0x08, "PKTCTRL0"}, {0x0B, "FSCTRL1"}, {0x0D, "FREQ2"}, {0x0E, "FREQ1"}, {0x0F, "FREQ0"},
        {0x10, "MDMCFG4"}, {0x11, "MDMCFG3"}, {0x12, "MDMCFG2"}, {0x15, "DEVIATN"}, {0x18, "MCSM0"},
        {0x19, "FOCCFG"}, {0x1B, "AGCCTRL2"}, {0x1C, "AGCCTRL1"}, {0x1D, "AGCCTRL0"}, {0x21, "FREND1"}};
    JsonObject regs = o["regs"].to<JsonObject>();
    char hex[5];
    for (const auto& k : kRegs) {
        snprintf(hex, sizeof hex, "0x%02X", r.readReg(k.reg));
        regs[k.name] = hex;
    }
    o["marcState"] = r.status(0x35) & 0x1F;
    o["chipVersion"] = r.status(0x31);
    o["rssiRegDbm"] = r.readRssi();
    o["gdo0"] = digitalRead(r.gdo0());
    r.unlock();
}

String RFManager::getDiag433JSON() {
    JsonDocument doc;
    radioDiag(doc.to<JsonObject>(), radios_[0], caps_[0]);
    JsonObject u = doc["lastUndecoded"].to<JsonObject>();
    u["count433"] = linkraUnparsed.count[0];
    u["count868"] = linkraUnparsed.count[1];
    u["pulses"] = linkraUnparsed.lastPulses;
    u["durationUs"] = linkraUnparsed.lastDurationUs;
    u["rssi"] = linkraUnparsed.lastRssi;
    u["is868"] = linkraUnparsed.lastIs868;
    JsonArray pg = u["pulseGap"].to<JsonArray>();
    for (int i = 0; i < 16; i++) pg.add(linkraUnparsed.lastPulseGap[i]);
    String out;
    serializeJson(doc, out);
    return out;
}

String RFManager::getDiag868JSON() {
    JsonDocument doc;
    radioDiag(doc.to<JsonObject>(), radios_[1], caps_[1]);
    doc["wmbusActive"] = wmbus_.active();
    String out;
    serializeJson(doc, out);
    return out;
}
