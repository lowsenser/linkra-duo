#pragma once
// Wireless M-Bus T1/C1 in CC1101 packet mode (868 radio). The chip searches the
// 0x543D sync word itself; a FIFO interrupt on GDO0 wakes the "wmbus" task, which
// drains the FIFO and hands complete frames to wmbus::decode (src/rf/wmbus.cpp).
// Decoded telegrams go to the signal pipeline (never processed in this task).
#include <Arduino.h>

#include "cc1101_radio.h"
#include "rf_profiles.h"
#include "wmbus.h"

class WmbusRadio {
public:
    struct Stats {
        uint32_t syncs = 0, ok = 0, bad = 0, overflow = 0;
        char lastError[48] = "";
        uint8_t version = 0, marc = 0, rxbytes = 0, pktctrl0 = 0, mdmcfg2 = 0, iocfg0 = 0;
        uint32_t isr = 0, wakes = 0, maxFill = 0, isrUs = 0, latencyUs = 0, wakeUs = 0, spiUs = 0;
        uint8_t firstRx = 0, mdmcfg4 = 0, mdmcfg3 = 0, deviatn = 0, freq2 = 0, freq1 = 0, freq0 = 0;
    };
    // Rejection statistics for tuning (review P3: measure the CRC rate first)
    struct ErrStats {
        uint32_t start = 0;                       // sync on noise (no valid L/C)
        uint32_t kind[3][6] = {};                 // [T1,C1A,C1B][ErrKind]
        uint32_t crcBlock[8] = {};                // failing CRC block (7 = 7 or later)
        int32_t rssiSum[2] = {}, lqiSum[2] = {}, festSum[2] = {};   // [ok, bad]
        uint32_t n[2] = {};
        void note(const wmbus::Frame& f, int rssi, int lqi, int fest);
    };
    // decoded telegram: JSON, receive profile index
    typedef void (*FrameSink)(const char* json, int profile);
    typedef void (*FailHook)(int profile);   // frame rejected (unparsed statistics)

    void begin(Cc1101Radio& radio, FrameSink sink, FailHook fail);
    // Caller holds the radio lock and has paused the pulse capture.
    void enter(const RxProfile& p, int profileIdx);
    void leave();
    bool active() const { return active_; }

    Stats stats;
    ErrStats err;

private:
    static void IRAM_ATTR fifoIsr(void* arg);
    static void taskFunc(void* arg);
    bool poll();   // true while a frame is being received
    void restart();

    Cc1101Radio* radio_ = nullptr;
    FrameSink sink_ = nullptr;
    FailHook fail_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool active_ = false;
    volatile int profile_ = -1;
    uint8_t buf_[640];
    size_t len_ = 0, want_ = 0;
    uint32_t lastByteUs_ = 0, lastDiag_ = 0;
    int rssiAtSync_ = -128, lqi_ = 0, freqEst_ = 0;
};
