#pragma once
// Pulse capture for one CC1101 (both radios use this class).
//
// The RMT peripheral timestamps every edge of GDO0 in hardware; the RX ISR copies
// each block into a symbol ring in internal RAM (no interrupt per edge). One task
// ("rfCapture", 1 ms) serves all radios:
//   - reads the RSSI (noise floor, threshold, live level frames for the web UI),
//   - turns the symbols into timed level segments,
//   - cuts telegrams: OOK after RMT idle (end of package), FSK from the RSSI
//     (CarrierFramer, 2.5 ms pre-trigger taken from the ring),
//   - builds the rtl_433 pulse train and hands it to the decoder with metadata.
// Replaces the former rtl_433_ESP receiver task, rx433_rmt and the 868 GPIO ISR.
//
// Cache safety: the ISR touches only internal RAM and IRAM code. It never calls
// rmt_receive() (in flash with this sdkconfig); at the end of a package it sets
// needArm_ and wakes the task, which re-arms the channel within microseconds.
// Both int_wdt trails (2026-11-30/12-01) showed the lockup at the start of a flash
// operation while an RMT ISR kept running on that core.
#include <Arduino.h>
#include <driver/rmt_rx.h>

#include "capture_logic.h"
#include "cc1101_radio.h"
#include "rtl_433_decoder.h"

class PulseCapture {
public:
    struct Stats {
        uint32_t frames = 0;      // packages (OOK) / carrier receptions (FSK) seen
        uint32_t accepted = 0;    // handed to the decoder
        uint32_t tooShort = 0;    // fewer than minPairs pulses
        uint32_t belowLevel = 0;  // OOK: peak below threshold (dropped with hard gate)
        uint32_t softPass = 0;    // OOK: below threshold but decoded (soft gate)
        uint32_t aborted = 0;     // FSK: carrier longer than the limit
        uint32_t overflow = 0;    // symbol ring overrun (task too slow)
        uint32_t rearms = 0;      // RMT channel restarted by the supervisor
        uint32_t symbols = 0;     // RMT symbols received
        uint32_t lastPulses = 0;
        int lastPeak = -128;
        uint32_t maxLoopUs = 0;   // longest service() call
        uint32_t armDelayMaxUs = 0;   // longest delay package end → receiver re-armed
    };

    bool begin(Cc1101Radio& radio, uint32_t memBlockSymbols);
    bool ok() const { return chan_ != nullptr; }

    // Profile switches (scheduler): pause before reconfiguring the radio, resume after.
    void pause();
    void resume(const capture::CaptureParams& cp, const RxMeta& meta);
    bool paused() const { return paused_; }

    void setSensitivity(int level);      // threshold = noise floor + 3/6/9/12 dB
    int sensitivity() const { return level_; }

    // Live values (written by the capture task)
    volatile int rssi = -128;
    int noiseFloor() const { return noise_.average(); }
    int threshold() const { return noise_.threshold() + squelch_.db(); }   // incl. noise squelch
    int squelchDb() const { return squelch_.db(); }
    bool receiving() const { return receiving_; }
    const Stats& stats() const { return st_; }
    const capture::CaptureParams& params() const { return cp_; }
    const RxMeta& meta() const { return meta_; }
    Cc1101Radio& radio() { return *radio_; }

    volatile bool packetMode = false;    // radio is in wM-Bus packet mode (capture paused)

    // Live level frame accumulation (read and reset by the task every 200 ms)
    int framePeak = -128;
    long frameSum = 0;
    int frameN = 0;

    // Capture task (one for all radios): service() runs every millisecond
    static void startTask(PulseCapture* caps, int n);
    void service(uint32_t nowUs);
    void armIfNeeded();   // capture task: re-arm after the ISR saw the end of a package

private:
    struct Anchor { uint32_t head; uint32_t tUs; uint8_t last; };
    struct Seg { uint8_t level; uint32_t dur; uint32_t endUs; };
    static constexpr uint32_t SYM_N = 2048;   // internal RAM, drained every ms (~20 ms of FSK noise)
    static constexpr uint32_t ANC_N = 128;
    static constexpr uint32_t SEG_N = 16384;
    static constexpr uint32_t RSSI_N = 2048;
    static constexpr int CHUNK_SYM = 128;

    static bool IRAM_ATTR onRecv(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t* ed, void* user);
    bool createChannel();
    void deleteChannel();
    void startReceive();
    void rearm(const char* why);
    void drainSymbols(uint32_t nowUs);
    void appendSeg(uint8_t level, uint32_t dur, uint32_t endUs);
    void finishOokPackage();
    void finishFskTelegram(uint32_t winStart, uint32_t winEnd, int peak);
    void submit(unsigned m, int peak, bool below);
    int rssiPeak(uint32_t fromUs, uint32_t toUs) const;

    Cc1101Radio* radio_ = nullptr;
    rmt_channel_handle_t chan_ = nullptr;
    uint32_t memSymbols_ = 96;
    rmt_receive_config_t rxCfg_ = {};
    rmt_symbol_word_t* chunk_ = nullptr;      // internal RAM, filled by the driver
    rmt_symbol_word_t* sym_ = nullptr;        // internal RAM ring, written by the ISR
    Anchor* anc_ = nullptr;                   // internal RAM ring, written by the ISR
    volatile uint32_t symHead_ = 0, ancHead_ = 0;
    volatile bool armFailed_ = false;
    volatile bool needArm_ = false;           // ISR: package ended, task must call rmt_receive()
    volatile uint32_t lastEndUs_ = 0;         // ISR: time of the last package end
    uint32_t symTail_ = 0, ancTail_ = 0;
    Seg* seg_ = nullptr;                      // PSRAM ring of timed segments
    uint32_t segHead_ = 0;
    uint32_t pkgStart_ = 0;                   // OOK: first segment of the current package
    uint32_t lastSegEndUs_ = 0;
    uint32_t lastAnchorMs_ = 0;
    struct RssiSample { uint32_t tUs; int8_t rssi; };
    RssiSample* rh_ = nullptr;                // RSSI history (level gate)
    uint32_t rhHead_ = 0;
    uint8_t* lv_ = nullptr;                   // scratch for buildTrain (PSRAM)
    uint32_t* du_ = nullptr;

    SemaphoreHandle_t mtx_ = nullptr;         // service() vs pause()/resume()
    volatile bool paused_ = true;
    uint32_t pausedMs_ = 0;
    capture::CaptureParams cp_;
    RxMeta meta_;
    capture::NoiseTracker noise_;
    capture::CarrierFramer framer_;
    capture::Squelch squelch_;
    // learned squelch per receive profile, then per A/B variant of the tuning slot
    capture::Squelch::State profSquelch_[RX_PROFILE_COUNT + capture::Squelch::kSlots - 1] = {};
    int sqIndex_ = -1;   // entry in use
    uint32_t sqNextMs_ = 0, sqLastCount_ = 0;
    bool sqHaveBase_ = false;
    int level_ = 1;
    bool receiving_ = false;
    uint32_t lastAboveUs_ = 0;
    int8_t freqEst_ = 0;
    uint32_t tick_ = 0;
    // FSK: telegram waiting until the symbols up to its end have arrived
    bool pending_ = false;
    uint32_t pendStart_ = 0, pendEnd_ = 0, pendSince_ = 0;
    int pendPeak_ = -128;
    Stats st_;
};
