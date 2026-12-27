#pragma once
// Pure logic of the pulse capture, shared by both CC1101 radios (no Arduino, no
// RMT). Host test: tests/rf_capture_test.cpp.
//
//   CaptureParams   how a receive profile is captured (OOK: idle framing, FSK: carrier framing)
//   buildTrain      level/duration segments -> rtl_433 pulse/gap arrays (glitch merge,
//                   isolated-spike folding for OOK)
//   NoiseTracker    noise floor and receive threshold from the 1-ms RSSI samples
//   CarrierFramer   FSK: start/end of a telegram from the RSSI (pre-trigger, end hold, abort)
//   levelPass       OOK level gate (off / soft / hard)
//   Squelch         per-profile noise squelch: raises the threshold while a profile floods
//                   the decoder with undecodable trains, lowers it slowly when quiet

#include <cstddef>
#include <cstdint>

#include "rf_profiles.h"

namespace capture {

struct CaptureParams {
    bool ook = true;            // OOK: idle framing; FSK: carrier (RSSI) framing
    uint16_t minPulseUs = 50;   // segments shorter than this are merged into the neighbour
    uint16_t foldHighUs = 150;  // OOK: isolated carrier spikes shorter than this become gap time (0 = off)
    uint32_t idleUs = 10000;    // OOK: end of package after this silence; FSK: RMT flush interval
    uint8_t levelGate = 2;      // 0 off, 1 soft, 2 hard
    uint32_t preTriggerUs = 2500;  // FSK: segments before the RSSI start that belong to the telegram
    uint32_t endHoldUs = 3000;     // FSK: telegram ends after RSSI stayed below threshold this long
    uint32_t maxUs = 250000;       // FSK: longer receptions are noise -> abort
    unsigned minPairs = 17;        // fewer pulse/gap pairs are dropped; FSK: pairs = runs of ones, depends on the data
    uint8_t squelchHigh = 6;       // noise squelch, see RxProfile
    uint8_t squelchMax = 12;
    uint8_t squelchSlot = 0;
};

// Defaults per modulation; a profile overrides minPulseUs/levelGate/idleUs/foldHighUs.
CaptureParams paramsFor(const RxProfile& p);

// Segments (level 1 = carrier/pulse) -> pulse/gap arrays. lv/du are scratch and get
// rewritten. Returns the number of pulse/gap pairs; totalUs = duration of the train.
// The train starts with the first pulse; a trailing pulse gets a gap of trailingGapUs.
unsigned buildTrain(uint8_t* lv, uint32_t* du, unsigned m, const CaptureParams& cp, int* pulse, int* gap,
                    unsigned maxPairs, uint32_t trailingGapUs, uint32_t& totalUs);

// Noise floor = mean RSSI over kSamples while idle (the first window includes all samples
// so that it can leave the start value); threshold = floor + delta.
class NoiseTracker {
public:
    static constexpr int kSamples = 1000;
    static constexpr int kStartThreshold = -105;
    void setDelta(int dB) { delta_ = dB; if (boot_) threshold_ = average_ + delta_; }
    int delta() const { return delta_; }
    // returns true when a new average was computed
    bool sample(int rssi, bool receiving);
    int average() const { return average_; }
    int threshold() const { return threshold_; }
    bool bootstrapped() const { return boot_; }
    // after a retune: keep the old floor until the next window, which includes all samples
    // (with the floor of a quieter profile everything could count as "receiving")
    void reset() { sum_ = 0; n_ = 0; boot_ = false; }

private:
    long sum_ = 0;
    int n_ = 0;
    int average_ = -128;
    int threshold_ = kStartThreshold;
    int delta_ = 6;
    bool boot_ = false;
};

// FSK telegram detection on the RSSI. Call tick() once per RSSI sample.
class CarrierFramer {
public:
    enum class Event : uint8_t { None, Start, End, Abort };
    Event tick(uint32_t nowUs, int rssi, int threshold, const CaptureParams& cp);
    bool active() const { return active_; }
    uint32_t startUs() const { return start_; }   // first sample above threshold
    uint32_t endUs() const { return end_; }       // last sample above threshold
    int peak() const { return peak_; }
    void reset() { active_ = false; }

private:
    bool active_ = false;
    uint32_t start_ = 0, end_ = 0;
    int peak_ = -128;
};

// Noise squelch of one receive profile. Real sensors send a few telegrams per minute;
// a profile that produces more than its limit (default kHigh) of undecodable trains per second is picking up
// noise (e.g. FSK 38 kbit/s with a 15 us minimum pulse) and would starve the decoder.
// Raise its threshold in 2-dB steps (default max kMaxDb); lower it by 1 dB per kLowerMs once it
// has been quiet for kHoldMs. The value is kept per profile across rotations.
class Squelch {
public:
    static constexpr int kMaxDb = 12;
    static constexpr uint32_t kHigh = 6;       // undecoded trains per second
    static constexpr int kSlots = 4;           // 0 = per profile, 1..3 = A/B variants of the tuning slot
    static constexpr uint32_t kLow = 1;
    static constexpr uint32_t kHoldMs = 30000;
    static constexpr uint32_t kLowerMs = 10000;
    // call once per second of active reception with the undecoded trains of that second
    int update(uint32_t undecodedPerSec, uint32_t nowMs);
    int db() const { return db_; }
    void set(int db) { db_ = db < 0 ? 0 : db > max_ ? max_ : db; }
    void setLimits(uint32_t high, int maxDb) {
        high_ = high;
        max_ = maxDb < 0 ? 0 : maxDb > kMaxDb ? kMaxDb : maxDb;
        set(db_);
    }
    // Learned value and how long this profile has been quiet, kept while another profile is
    // active: short visits (6 s) add up, otherwise their squelch would never come down.
    struct State { int8_t db = 0; bool raised = false; uint32_t sinceRaiseMs = 0, sinceLowerMs = 0; };
    State save(uint32_t nowMs) const { return {(int8_t)db_, raised_, nowMs - lastRaiseMs_, nowMs - lastLowerMs_}; }
    void restore(const State& s, uint32_t nowMs) {
        set(s.db);
        raised_ = s.raised;
        lastRaiseMs_ = nowMs - s.sinceRaiseMs;
        lastLowerMs_ = nowMs - s.sinceLowerMs;
    }

private:
    int db_ = 0;
    int max_ = kMaxDb;
    uint32_t high_ = kHigh;
    uint32_t lastRaiseMs_ = 0, lastLowerMs_ = 0;
    bool raised_ = false;
};

// OOK level gate: should a package with this peak go to the decoders?
inline bool levelPass(int peak, int threshold, uint8_t gate) { return gate < 2 || peak >= threshold; }

}  // namespace capture
