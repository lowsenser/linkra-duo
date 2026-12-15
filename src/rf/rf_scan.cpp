#include "rf_scan.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>

void ScanEngine::initBand(Band& b) {
    const float step = b.cfg.effectiveStepMHz();
    int n = (int)((b.cfg.endFreqMHz - b.cfg.startFreqMHz) / step) + 1;
    if (n > SWEEP_MAX_FREQS) n = SWEEP_MAX_FREQS;
    if (n < 1) n = 1;
    b.freqCount = n;
    b.currentIdx = 0;
    b.stepStartMs = 0;
    b.cycleCount = 0;
    b.complete = false;
    b.smartDwellActive = false;
    b.rssiPeak = -140;
    b.rssiSum = 0;
    b.rssiSamples = 0;
    b.currentFreqMHz = 0;
    b.signalsThisStep = 0;
    if (b.heatmap) heap_caps_free(b.heatmap);
    b.heatmap = (FreqHeatmapEntry*)heap_caps_calloc(n, sizeof(FreqHeatmapEntry), MALLOC_CAP_SPIRAM);
    if (b.heatmap)
        for (int i = 0; i < n; i++) {
            b.heatmap[i].freqMHz = b.cfg.startFreqMHz + i * step;
            b.heatmap[i].rssiPeak = -140;
            b.heatmap[i].rssiAvgCurrent = -128;
        }
}

void ScanEngine::tune(int radio, float mhz) {
    radios_[radio].setFrequency(mhz);
    caps_[radio].rssi = -128;
}

void ScanEngine::startSweep(const SweepConfig& cfg) {
    sweep_.cfg = cfg;
    sweepRadio_ = cfg.startFreqMHz > 800.0f ? 1 : 0;
    initBand(sweep_);
    radios_[sweepRadio_].setBandwidth(cfg.bwKHz());
    sweepStartMs_ = millis();
    mode_ = ScanMode::CONTINUOUS_SWEEP;
    Serial.printf("[RF] Sweep %s: %.1f-%.1f MHz, %d Schritte, %lu ms je Schritt\n", sweepRadio_ ? "868" : "433",
                  cfg.startFreqMHz, cfg.endFreqMHz, sweep_.freqCount, (unsigned long)cfg.dwellMs);
}

void ScanEngine::startDual(const SweepConfig& cfg433, const SweepConfig& cfg868) {
    dual_[0].cfg = cfg433;
    dual_[1].cfg = cfg868;
    for (int r = 0; r < 2; r++) {
        initBand(dual_[r]);
        radios_[r].setBandwidth(dual_[r].cfg.bwKHz());
    }
    dualDurationMs_ = max(cfg433.durationMs, cfg868.durationMs);
    dualStartMs_ = millis();
    mode_ = ScanMode::DUAL_SCAN;
    Serial.printf("[RF] Dual-Scan: 433 %d Schritte, 868 %d Schritte\n", dual_[0].freqCount, dual_[1].freqCount);
}

void ScanEngine::flushStep(Band& b) {
    if (!b.heatmap || !b.rssiSamples) return;
    FreqHeatmapEntry& e = b.heatmap[b.currentIdx];
    e.rssiAvgCurrent = (int)(b.rssiSum / b.rssiSamples);
    if (b.rssiPeak > e.rssiPeak) e.rssiPeak = b.rssiPeak;
    e.rssiSum += b.rssiSum;
    e.rssiSamples += b.rssiSamples;
    e.sweepCycles = b.cycleCount + 1;
    e.signalsDecoded += b.signalsThisStep;
}

bool ScanEngine::step(uint32_t now) {
    if (mode_ == ScanMode::CONTINUOUS_SWEEP) {
        Band& b = sweep_;
        if (b.cfg.durationMs && now - sweepStartMs_ > b.cfg.durationMs) { mode_ = ScanMode::FIXED; return false; }
        if (b.stepStartMs == 0) {
            b.stepStartMs = now;
            b.currentFreqMHz = b.cfg.startFreqMHz + b.currentIdx * b.cfg.effectiveStepMHz();
            tune(sweepRadio_, b.currentFreqMHz);
            return true;
        }
        const int rssi = caps_[sweepRadio_].rssi;
        if (rssi > b.rssiPeak) b.rssiPeak = rssi;
        b.rssiSum += rssi;
        b.rssiSamples++;
        if (now - b.stepStartMs < b.cfg.dwellMs) return true;
        flushStep(b);
        b.rssiPeak = -140; b.rssiSum = 0; b.rssiSamples = 0; b.signalsThisStep = 0;
        if (++b.currentIdx >= b.freqCount) { b.currentIdx = 0; b.cycleCount++; }
        b.stepStartMs = 0;   // next call tunes
        return true;
    }
    if (mode_ == ScanMode::DUAL_SCAN) {
        if (dualDurationMs_ && now - dualStartMs_ > dualDurationMs_) { mode_ = ScanMode::FIXED; return false; }
        const bool a = stepDual(dual_[0], 0, now);
        const bool b = stepDual(dual_[1], 1, now);
        if (!a && !b) { mode_ = ScanMode::FIXED; return false; }
        return true;
    }
    return false;
}

bool ScanEngine::stepDual(Band& b, int radio, uint32_t now) {
    if (b.complete || !radios_[radio].ok()) return false;
    if (b.stepStartMs == 0) {
        b.stepStartMs = now;
        b.currentFreqMHz = b.cfg.startFreqMHz + b.currentIdx * b.cfg.effectiveStepMHz();
        tune(radio, b.currentFreqMHz);
        return true;
    }
    const int rssi = caps_[radio].rssi;
    const bool signalActive = rssi > caps_[radio].noiseFloor() + 10;
    if (rssi > b.rssiPeak) b.rssiPeak = rssi;
    b.rssiSum += rssi;
    b.rssiSamples++;
    // Smart dwell: stay while a signal is on the air (decoding), release 500 ms after it
    if (signalActive) { b.smartDwellActive = true; b.smartDwellStartMs = now; }
    else if (b.smartDwellActive && now - b.smartDwellStartMs > 500) b.smartDwellActive = false;
    const uint32_t elapsed = now - b.stepStartMs;
    if (elapsed < b.cfg.dwellMs || (b.smartDwellActive && elapsed < b.cfg.dwellMs * 3)) return true;
    flushStep(b);
    if (++b.currentIdx >= b.freqCount) {
        b.cycleCount++;
        const uint32_t maxCycles =
            b.cfg.durationMs ? (uint32_t)((float)b.cfg.durationMs / (b.freqCount * b.cfg.dwellMs)) : 0;
        if (maxCycles && b.cycleCount >= maxCycles) { b.complete = true; return false; }
        b.currentIdx = 0;
    }
    b.rssiPeak = -140; b.rssiSum = 0; b.rssiSamples = 0; b.smartDwellActive = false; b.signalsThisStep = 0;
    b.stepStartMs = 0;
    return true;
}

static const char* bwName(uint8_t m) {
    switch (m) {
        case 0xf7: return "58k";
        case 0xc7: return "102k";
        case 0x87: return "203k";
        case 0x57: return "325k";
        default: return "102k";
    }
}

String ScanEngine::sweepStatusJson(float freq433, float freq868) const {
    JsonDocument doc;
    switch (mode_) {
        case ScanMode::FIXED: doc["mode"] = "fixed"; break;
        case ScanMode::CONTINUOUS_SWEEP: doc["mode"] = "sweep"; break;
        case ScanMode::DUAL_SCAN: doc["mode"] = "dualscan"; break;
        case ScanMode::DUAL_MODULATION: doc["mode"] = "dualmod"; break;
    }
    doc["freq433"] = freq433;
    doc["freq868"] = freq868;
    if (mode_ == ScanMode::CONTINUOUS_SWEEP) {
        const SweepConfig& c = sweep_.cfg;
        doc["currentFreq"] = sweep_.currentFreqMHz;
        doc["cycle"] = sweep_.cycleCount;
        doc["freqCount"] = sweep_.freqCount;
        doc["dwellMs"] = c.dwellMs;
        doc["durationMs"] = c.durationMs;
        doc["startMHz"] = c.startFreqMHz;
        doc["endMHz"] = c.endFreqMHz;
        doc["bw"] = bwName(c.bwMDMCFG4);
        const uint32_t elapsed = millis() - sweepStartMs_;
        doc["elapsedMs"] = elapsed;
        if (c.durationMs && elapsed < c.durationMs) doc["remainingMs"] = c.durationMs - elapsed;
        if (sweep_.stepStartMs) {
            const uint32_t d = millis() - sweep_.stepStartMs;
            if (d < c.dwellMs) doc["dwellRemaining"] = c.dwellMs - d;
        }
        doc["band"] = sweepRadio_ ? "868" : "433";
    }
    String out;
    serializeJson(doc, out);
    return out;
}

static void heatmapArray(JsonArray arr, const FreqHeatmapEntry* h, int n) {
    if (!h) return;
    for (int i = 0; i < n; i++) {
        JsonObject e = arr.add<JsonObject>();
        e["freq"] = h[i].freqMHz;
        e["rssiPeak"] = h[i].rssiPeak;
        e["rssiAvg"] = h[i].rssiAvgCurrent;
        e["signals"] = h[i].signalsDecoded;
        e["cycles"] = h[i].sweepCycles;
    }
}

String ScanEngine::heatmapJson() const {
    if (!sweep_.heatmap || !sweep_.freqCount) return "[]";
    JsonDocument doc;
    heatmapArray(doc.to<JsonArray>(), sweep_.heatmap, sweep_.freqCount);
    String out;
    serializeJson(doc, out);
    return out;
}

String ScanEngine::dualStatusJson() const {
    JsonDocument doc;
    const bool on = mode_ == ScanMode::DUAL_SCAN;
    doc["mode"] = on ? "dualscan" : "fixed";
    doc["elapsedMs"] = on ? millis() - dualStartMs_ : 0;
    doc["durationMs"] = dualDurationMs_;
    for (int r = 0; r < 2; r++) {
        const Band& b = dual_[r];
        JsonObject m = doc[r ? "module868" : "module433"].to<JsonObject>();
        m["freq"] = b.currentFreqMHz;
        m["step"] = b.currentIdx;
        m["steps"] = b.freqCount;
        m["cycle"] = b.cycleCount;
        m["complete"] = b.complete;
        m["smartDwell"] = b.smartDwellActive;
        m["dwellMs"] = b.cfg.dwellMs;
        m["startMHz"] = b.cfg.startFreqMHz;
        m["endMHz"] = b.cfg.endFreqMHz;
        m["signalsThisStep"] = b.signalsThisStep;
    }
    String out;
    serializeJson(doc, out);
    return out;
}

String ScanEngine::dualHeatmapJson() const {
    JsonDocument doc;
    heatmapArray(doc["heatmap433"].to<JsonArray>(), dual_[0].heatmap, dual_[0].freqCount);
    heatmapArray(doc["heatmap868"].to<JsonArray>(), dual_[1].heatmap, dual_[1].freqCount);
    String out;
    serializeJson(doc, out);
    return out;
}
