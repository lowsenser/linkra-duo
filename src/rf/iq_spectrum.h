#pragma once
// I/Q spectrum of one CC1101 for the waterfall page (expert mode).
//
// The radio is borrowed: the scheduler pauses the normal reception of that module and
// hands it over, the task "iqSpec" (exists only while needed) switches the test outputs
// on, records snapshots with the camera port (DMA, 23 clocks per sample), computes
// spectra and stores finished rows in PSRAM. The browser fetches the rows; without a
// fetch for LEASE_MS the module goes back to normal reception by itself. Receive only.
//
// While the outputs are active GDO1 (= MISO) carries a clock, so nobody else may use
// the SPI bus of that module: the task holds the radio lock the whole time.
#include <Arduino.h>

#include <atomic>

#include "cc1101_radio.h"
#include "iq_logic.h"

class IqSpectrum {
public:
    struct Config { bool is868 = false; double freqMHz = 433.92; float spanKHz = 406.25f; int fft = 512; int rowsPerS = 10; };
    enum class State : uint8_t { Off, Starting, Running, Error };
    static constexpr uint32_t LEASE_MS = 10000;
    static constexpr size_t HEADER = 32;

    void begin(int gdo2_433, int gdo2_868);

    // Web side
    bool available(bool is868) const { return gdo2_[is868 ? 1 : 0] >= 0; }
    static const char* check(const Config& c);    // nullptr = valid, else German text
    void request(const Config& c);                // start or change; visible at once
    void requestStop();
    String statusJson() const;
    // Header plus rows from seq on (docs/web-ui.md). Renews the lease. Returns the length.
    size_t read(uint32_t since, uint8_t* out, size_t cap);
    static constexpr size_t ROW_MAX = 4 + 2 * iq::Spectrum::MAX_N;
    static constexpr size_t readMax() { return HEADER + 16 * ROW_MAX; }

    // Scheduler side
    int wanted(uint32_t* gen = nullptr) const;                           // module asked for, -1 = none
    int owned() const { return owned_; }          // module lent to the task, -1 = none
    bool start(int module, uint32_t gen, Cc1101Radio& radio);
    bool finished() const { return done_; }
    void release() { done_ = false; owned_ = -1; }
    void fail(uint32_t gen, const char* text);    // request gen could not be carried out; ignored if it changed or stopped meanwhile

private:
    static constexpr int ROWS = 64;
    static constexpr int BLOCKS = 6, BLOCK = 4092;   // one snapshot: 1067 samples, internal DMA memory
    static constexpr int XBLOCKS = 24, XBLOCK = 4064;  // long snapshot: up to 4240 samples, PSRAM (whole cache lines)
    struct Hw;
    static void taskFunc(void* arg);
    void run();
    void loop(Hw& hw);
    bool leaseOver();                             // ends the request if nobody fetches any more

    int8_t gdo2_[2] = {-1, -1};
    // Everything shared with the web task is protected by mtx_
    StaticSemaphore_t mtxMem_;
    SemaphoreHandle_t mtx_ = nullptr;
    Config cfg_;
    uint32_t gen_ = 0;
    uint8_t* rows_ = nullptr;                     // ROWS x (time, mean[], peak[]), allocated once in PSRAM
    uint32_t head_ = 0, first_ = 0;               // sequence numbers: next row, oldest row of this configuration
    char error_[64] = "";
    bool want_ = false;
    State state_ = State::Off;
    uint32_t leaseMs_ = 0;
    uint32_t startGen_ = 0;                       // request the running task was started for
    float coverage_ = 0;
    uint32_t lost_ = 0;                           // snapshots without a clean word boundary
    std::atomic<bool> done_{false};
    std::atomic<int> owned_{-1};
    Cc1101Radio* radio_ = nullptr;
};
