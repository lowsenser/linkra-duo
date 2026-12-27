#pragma once
// RF manager: thin facade over the RF modules (since 0.8.1).
//
//   Cc1101Radio      src/rf/cc1101_radio   one driver class, two instances (433, 868)
//   PulseCapture     src/rf/rf_capture     RMT capture + framing for both radios, task "rfCapture"
//   rtl_433 decoder  lib/rtl_433_ESP_433   decoder only (rtl_433_decoder.h), task "rfDecoder"
//   SignalPipeline   src/rf/rf_pipeline    filters, DB, MQTT, SSE, task "rfPipe"
//   WmbusRadio       src/rf/wmbus_radio    wM-Bus packet mode on the 868 radio, task "wmbus"
//   ProfileScheduler src/rf/rf_scheduler   rotation, pin, tune, watchdog, sweeps, task "rfProfiles"
//   ScanEngine       src/rf/rf_scan        frequency sweeps (stepped by the scheduler)
//   IqSpectrum       src/rf/iq_spectrum    I/Q spectrum for the waterfall page, task "iqSpec" on demand
//   diagnostics      src/rf/rf_diag        status JSON, 868 trace
#include <Arduino.h>

#include "cc1101_radio.h"
#include "iq_spectrum.h"
#include "rf_capture.h"
#include "rf_pipeline.h"
#include "rf_profiles.h"
#include "rf_scan.h"
#include "rf_scheduler.h"
#include "rf_types.h"
#include "wmbus_radio.h"

class RFManager {
public:
    static RFManager& getInstance();
    void begin();

    RFStatusCache getStatusCache();
    RFModuleStatus getModuleStatus(bool module868);

    String getDiag868JSON();
    String getDiag433JSON();

    void setScanMode(ScanMode mode, const SweepConfig& cfg = SweepConfig());
    void startDualScan(const SweepConfig& cfg433, const SweepConfig& cfg868);
    ScanMode getScanMode() { return scan_.mode(); }

    void setRSSISensitivity(int level, bool module868 = false);
    int getRSSISensitivity(bool module868 = false);

    String getSweepStatusJSON();
    String getHeatmapJSON() { return scan_.heatmapJson(); }
    String getDualScanStatusJSON() { return scan_.dualStatusJson(); }
    String getDualScanHeatmapJSON() { return scan_.dualHeatmapJson(); }

    // Legacy API (hardware dual replaces time-division)
    void setDualModulation(bool enable, const DualModConfig& cfg = DualModConfig()) {}
    String getDualModStatusJSON();
    void tagDevice(const char* deviceKey, bool tagged) {}
    String getDeviceProfilesJSON() { return "[]"; }

    // Spectrum (expert page): nullptr = accepted, else the reason
    const char* startSpectrum(const IqSpectrum::Config& c);
    void stopSpectrum() { spectrum_.requestStop(); sched_.wake(); }
    IqSpectrum& spectrum() { return spectrum_; }

    // Receive profiles
    String getRxProfilesJSON();
    bool setTune(const RxProfile& params, uint32_t durationMs) { return sched_.setTune(params, durationMs); }
    void setProfileRotation(bool enabled) { sched_.setRotation(enabled); }
    bool pinProfile(const char* id, uint32_t durationMs) { return sched_.pinProfile(id, durationMs); }

private:
    RFManager() {}
    static void onDecoded(const char* json, const RxMeta& meta);
    static void onWmbusFrame(const char* json, int profile);
    static void onWmbusFail(int profile);
    static void onResult(int profile, bool decoded, uint32_t nowMs);

    Cc1101Radio radios_[2] = {
        Cc1101Radio(0, "433", {FSPI, CC1101_CS_433, CC1101_SCK_433, CC1101_MISO_433, CC1101_MOSI_433, CC1101_GDO0_433}),
        Cc1101Radio(1, "868", {HSPI, CC1101_CS_868, CC1101_SCK_868, CC1101_MISO_868, CC1101_MOSI_868, CC1101_GDO0_868}),
    };
    PulseCapture caps_[2];
    WmbusRadio wmbus_;
    SignalPipeline pipe_;
    ScanEngine scan_;
    IqSpectrum spectrum_;
    ProfileScheduler sched_;
};
