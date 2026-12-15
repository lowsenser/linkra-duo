#pragma once
// Frequency sweeps: single band (CONTINUOUS_SWEEP) and both bands in parallel
// (DUAL_SCAN with "smart dwell"). A state machine stepped every 10 ms by the
// scheduler task, which owns the radios – no extra task, no stop/wait dance.
#include <Arduino.h>

#include "cc1101_radio.h"
#include "rf_capture.h"
#include "rf_types.h"

class ScanEngine {
public:
    void begin(Cc1101Radio* radios, PulseCapture* caps) { radios_ = radios; caps_ = caps; }

    // Radios must be in their home profile; the scheduler restores them afterwards.
    void startSweep(const SweepConfig& cfg);
    void startDual(const SweepConfig& cfg433, const SweepConfig& cfg868);
    void stop() { mode_ = ScanMode::FIXED; }
    // returns false when the scan has ended (time limit, cycles done or stopped)
    bool step(uint32_t nowMs);
    ScanMode mode() const { return mode_; }
    void noteDecoded(bool is868) { (is868 ? dual_[1] : dual_[0]).signalsThisStep++; }

    String sweepStatusJson(float freq433, float freq868) const;
    String heatmapJson() const;
    String dualStatusJson() const;
    String dualHeatmapJson() const;

private:
    struct Band {
        SweepConfig cfg;
        FreqHeatmapEntry* heatmap = nullptr;
        int freqCount = 0, currentIdx = 0;
        uint32_t stepStartMs = 0, cycleCount = 0;
        bool smartDwellActive = false;
        uint32_t smartDwellStartMs = 0;
        int rssiPeak = -140;
        long rssiSum = 0;
        int rssiSamples = 0;
        float currentFreqMHz = 0;
        bool complete = false;
        uint32_t signalsThisStep = 0;
    };
    void initBand(Band& b);
    void tune(int radio, float mhz);
    bool stepDual(Band& b, int radio, uint32_t now);
    void flushStep(Band& b);

    Cc1101Radio* radios_ = nullptr;
    PulseCapture* caps_ = nullptr;
    volatile ScanMode mode_ = ScanMode::FIXED;
    // single-band sweep
    Band sweep_;
    int sweepRadio_ = 0;
    uint32_t sweepStartMs_ = 0;
    // dual scan
    Band dual_[2];
    uint32_t dualStartMs_ = 0, dualDurationMs_ = 0;
};
