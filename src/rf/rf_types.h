#pragma once
// Types shared by the RF modules and their users (web server, MQTT bridge).
#include <Arduino.h>

// Decoded RF signal (handed to the MQTT bridge)
struct RFSignal {
    uint32_t timestamp;
    float frequency;
    int rssi;
    String protocol;    // "model" from the rtl_433 JSON
    String data;        // full JSON
    String model;
    int id;
    float temperature;  // NAN if not present
    float humidity;     // NAN if not present
    int battery_ok;     // -1 if not present
    int channel;        // -1 if not present
    String rawMessage;
};

struct RFModuleStatus {
    bool moduleOk = false;
    bool receiving = false;
    float currentFreq = 433.92;
    int rssi = -128;
    uint32_t totalSignals = 0;
    uint32_t decodedSignals = 0;
    uint32_t unparsedSignals = 0;
    uint32_t lastUpdate = 0;
    int sensitivityLevel = 1;  // 0-3
    bool is868 = false;
};

struct RFStatusCache {
    RFModuleStatus module433;
    RFModuleStatus module868;
    uint32_t lastUpdate = 0;
};

enum class ScanMode : uint8_t {
    FIXED,
    CONTINUOUS_SWEEP,
    DUAL_SCAN,          // both modules sweep their bands
    DUAL_MODULATION,    // legacy (hardware dual replaces it)
};

struct DualModConfig {
    uint32_t ookDwellMs     = 24000;
    uint32_t fskDwellMs     = 6000;
    float fskDeviationKHz   = 47.607f;
    uint8_t bwMDMCFG4       = 0x87;
    uint32_t cycleMs() const { return ookDwellMs + fskDwellMs; }
    int ookPercent() const { return (int)(100.0f * ookDwellMs / cycleMs()); }
};

struct SweepConfig {
    float startFreqMHz  = 433.0;
    float endFreqMHz    = 435.0;
    float stepMHz       = 0;
    uint8_t bwMDMCFG4   = 0xc7;
    uint32_t dwellMs    = 30000;
    uint32_t durationMs = 300000;

    float bwKHz() const {
        switch (bwMDMCFG4) {
            case 0xf7: return 58.0f;
            case 0xc7: return 102.0f;
            case 0x87: return 203.0f;
            case 0x57: return 325.0f;
            default:   return 102.0f;
        }
    }
    float effectiveStepMHz() const { return stepMHz > 0 ? stepMHz : (bwKHz() / 2.0f) / 1000.0f; }
};

struct FreqHeatmapEntry {
    float freqMHz;
    int rssiPeak;
    int rssiAvgCurrent;
    int32_t rssiSum;
    uint32_t rssiSamples;
    uint32_t signalsDecoded;
    uint32_t signalsUnparsed;
    uint32_t sweepCycles;
};

#define SWEEP_MAX_FREQS 50
