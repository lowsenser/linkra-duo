#pragma once
// Receive-profile scheduler ("rfProfiles" task). The only place that reconfigures
// the radios: profile rotation (rflogic::Rotation), pinned and tuning profiles, the
// weather-station hunt, the register watchdog and the frequency sweeps. Requests from
// the web server arrive as commands, so no HTTP handler ever touches a radio.
#include <Arduino.h>

#include "cc1101_radio.h"
#include "iq_spectrum.h"
#include "rf_capture.h"
#include "rf_logic.h"
#include "rf_profiles.h"
#include "rf_scan.h"
#include "rf_types.h"
#include "wmbus_radio.h"

class ProfileScheduler {
public:
    struct ProfileStats {
        uint32_t visits = 0, decodes = 0, unparsed = 0, lastDecodeMs = 0, activeMs = 0;
    };

    void begin(Cc1101Radio* radios, PulseCapture* caps, WmbusRadio* wmbus, ScanEngine* scan, IqSpectrum* spectrum);

    // Web-facing requests (validated here, carried out by the task)
    bool pinProfile(const char* id, uint32_t durationMs);
    bool setTune(const RxProfile& params, uint32_t durationMs);
    void setRotation(bool enabled);
    void setScanMode(ScanMode mode, const SweepConfig& cfg);
    void startDualScan(const SweepConfig& cfg433, const SweepConfig& cfg868);
    void wake() { if (task_) xTaskNotifyGive(task_); }   // spectrum request waiting

    // Results from the pipeline / wM-Bus (other tasks; plain counters)
    void noteResult(int profile, bool decoded, uint32_t nowMs);
    void noteUnparsed(int profile);

    // State for the status JSON (read without lock; values are word-sized)
    int active(int radio) const { return active_[radio]; }
    uint32_t profileStartMs(int radio) const { return startMs_[radio]; }
    bool rotation() const { return rotation_; }
    int pinned() const { return pinned_; }
    int32_t pinnedRemainingMs() const { return pinned_ >= 0 ? (int32_t)(pinnedUntil_ - millis()) : 0; }
    const ProfileStats& stats(int idx) const { return stats_[idx]; }
    uint32_t dwell(int idx) const { return rot_.dwell(idx); }
    RxProfile effective(int idx) const;   // RX_PROFILES[idx] with tuning overrides
    ScanMode scanMode() const { return scan_->mode(); }

private:
    enum class CmdType : uint8_t { Pin, Tune, Rotation, Sweep, DualScan, Fixed };
    struct Cmd {
        CmdType type;
        int16_t profile;
        uint32_t ms;
        bool flag;
        RxProfile tune;
        SweepConfig a, b;
    };
    static void taskFunc(void* arg);
    void handle(const Cmd& c);
    void tick(uint32_t now);
    void apply(int idx);
    void applyHome();
    void spectrumStep();
    bool send(const Cmd& c);

    Cc1101Radio* radios_ = nullptr;
    PulseCapture* caps_ = nullptr;
    WmbusRadio* wmbus_ = nullptr;
    ScanEngine* scan_ = nullptr;
    IqSpectrum* spectrum_ = nullptr;
    QueueHandle_t cmdQ_ = nullptr;
    TaskHandle_t task_ = nullptr;
    rflogic::Rotation rot_{RX_PROFILES, RX_PROFILE_COUNT};
    static_assert(RX_PROFILE_COUNT <= 64, "rflogic::Rotation tracks at most 64 profiles");
    ProfileStats stats_[RX_PROFILE_COUNT];
    volatile int active_[2] = {-1, -1};
    volatile uint32_t startMs_[2] = {0, 0};
    uint32_t lastRegCheck_[2] = {0, 0};
    volatile bool rotation_ = true;
    volatile int pinned_ = -1;
    volatile uint32_t pinnedUntil_ = 0;
    RxProfile tuneParams_[2];
    bool tuneSet_[2] = {false, false};
};
