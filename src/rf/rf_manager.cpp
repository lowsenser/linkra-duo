#include "rf_manager.h"

#include <ArduinoJson.h>

#include "rf_hunt.h"
#include "rtl_433_decoder.h"

RFManager& RFManager::getInstance() {
    static RFManager inst;
    return inst;
}

// Decoder task: hand every decoded/classified telegram to the pipeline (copy + queue)
void RFManager::onDecoded(const char* json, const RxMeta& meta) { getInstance().pipe_.submit(json, meta); }

void RFManager::onWmbusFrame(const char* json, int profile) {
    RxMeta m;
    m.radio = 1;
    m.profile = profile;
    m.fsk = true;
    m.freqHz = (profile >= 0 ? RX_PROFILES[profile].freqMHz : 868.95f) * 1e6f;
    getInstance().pipe_.submit(json, m);
}

void RFManager::onWmbusFail(int profile) { getInstance().sched_.noteUnparsed(profile); }

void RFManager::onResult(int profile, bool decoded, uint32_t nowMs) { getInstance().sched_.noteResult(profile, decoded, nowMs); }

void RFManager::begin() {
    Serial.println("[RF] Starte beide CC1101 (433 OOK, 868 FSK/wM-Bus)...");
    for (auto& r : radios_) r.begin();   // a missing module is reported and skipped

    decoderBegin(onDecoded);             // rtl_433 decoders (both lanes), task "rfDecoder"
    pipe_.begin(onResult);
    RfHunt::get().begin();

    // RMT memory: 2 x 96 symbols = all four RX blocks of the S3
    for (int i = 0; i < 2; i++)
        if (radios_[i].ok()) caps_[i].begin(radios_[i], 96);
    PulseCapture::startTask(caps_, 2);

    wmbus_.begin(radios_[1], onWmbusFrame, onWmbusFail);
    scan_.begin(radios_, caps_);
    // 433: level 0 (+3 dB). Sensors arrive at -87..-89 dBm; with the floor at -96 dBm a
    // +6 dB threshold sat 1-3 dB below them and the OOK level gate dropped most telegrams
    // (soak 2026-11-25: 1 Nexus in 16 min). Noise floods are caught by the squelch.
    // 868: level 1 (+6 dB); its FSK framing works on the carrier and needs the margin.
    setRSSISensitivity(0, false);
    setRSSISensitivity(1, true);
    spectrum_.begin(CC1101_GDO2_433, CC1101_GDO2_868);
    sched_.begin(radios_, caps_, &wmbus_, &scan_, &spectrum_);   // home profiles, then rotation
    Serial.println("[RF] Funkteil bereit");
}

void RFManager::setRSSISensitivity(int level, bool is868) { caps_[is868 ? 1 : 0].setSensitivity(level); }

int RFManager::getRSSISensitivity(bool is868) { return caps_[is868 ? 1 : 0].sensitivity(); }

void RFManager::setScanMode(ScanMode mode, const SweepConfig& cfg) { sched_.setScanMode(mode, cfg); }

void RFManager::startDualScan(const SweepConfig& cfg433, const SweepConfig& cfg868) { sched_.startDualScan(cfg433, cfg868); }

String RFManager::getSweepStatusJSON() { return scan_.sweepStatusJson(radios_[0].frequency(), radios_[1].frequency()); }

const char* RFManager::startSpectrum(const IqSpectrum::Config& c) {
    if (const char* e = IqSpectrum::check(c)) return e;
    if (!spectrum_.available(c.is868)) return "GDO2 ist nicht angeschlossen";
    spectrum_.request(c);
    sched_.wake();
    return nullptr;
}

RFModuleStatus RFManager::getModuleStatus(bool is868) {
    const int m = is868 ? 1 : 0;
    RFModuleStatus s;
    s.moduleOk = radios_[m].ok();
    s.receiving = radios_[m].ok() && (!caps_[m].paused() || caps_[m].packetMode);
    s.currentFreq = radios_[m].frequency();
    s.rssi = caps_[m].rssi;
    s.totalSignals = pipe_.stats.decoded[m] + pipe_.stats.classified[m];
    s.decodedSignals = pipe_.stats.decoded[m];
    s.unparsedSignals = pipe_.stats.classified[m];
    s.sensitivityLevel = caps_[m].sensitivity();
    s.is868 = is868;
    s.lastUpdate = millis();
    return s;
}

RFStatusCache RFManager::getStatusCache() {
    RFStatusCache c;
    c.module433 = getModuleStatus(false);
    c.module868 = getModuleStatus(true);
    c.lastUpdate = millis();
    return c;
}

String RFManager::getDualModStatusJSON() {
    JsonDocument doc;
    doc["hardwareDual"] = true;
    doc["ookFreq"] = radios_[0].frequency();
    doc["fskFreq"] = radios_[1].frequency();
    doc["ookActive"] = radios_[0].ok();
    doc["fskActive"] = radios_[1].ok();
    doc["ookSignals"] = pipe_.stats.decoded[0] + pipe_.stats.classified[0];
    doc["fskSignals"] = pipe_.stats.decoded[1] + pipe_.stats.classified[1];
    String out;
    serializeJson(doc, out);
    return out;
}
