#pragma once
// Pure decision logic of the RF pipeline (no Arduino, no radio access), extracted from
// rf_manager.cpp so it can be tested on the host: tests/rf_logic_test.cpp.
//
//   - plausibility of decoded values (noise phantoms report 160 °C, 205 %, 4100 hPa)
//   - device key "model_id" (same rule as the web UI)
//   - fixed-size hash/time tables instead of growing maps (review 01 H4)
//   - confirmation rule: a NEW device counts only after its 2nd telegram within 15 min
//   - DB write throttle: a stored device is rewritten at most every 15 min
//   - receive-profile rotation: which profile a CC1101 should use next

#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>
#include <string>

#include "rf_profiles.h"

namespace rflogic {

// Name of the first implausible field of a decoded telegram, nullptr if all are plausible.
// Checks temperature_*_C/_F, humidity*, pressure_hPa, wind_*_m_s / wind_*_km_h.
const char* implausibleField(JsonObjectConst telegram);

// "model_id"; string ids are appended as they are, numeric ids as integer, no id -> "model".
std::string deviceKey(const char* model, JsonVariantConst id);

// FNV-1a; never 0 (0 marks a free slot).
uint32_t keyHash(const char* s, size_t n);
inline uint32_t keyHash(const std::string& s) { return keyHash(s.data(), s.size()); }

struct HashTime { uint32_t hash; uint32_t ms; };

// Fixed table: lookup returns the slot of h, or (found=false) a free slot, else the
// one with the oldest timestamp. Memory stays N * 8 bytes whatever arrives.
template <size_t N>
class HashTimeTable {
public:
    HashTime& lookup(uint32_t h, uint32_t now, bool& found) {
        size_t victim = N;
        for (size_t i = 0; i < N; i++) {
            if (t_[i].hash == h) { found = true; return t_[i]; }
            if (victim < N && !t_[victim].hash) continue;      // already have a free slot
            if (!t_[i].hash || victim == N || now - t_[i].ms > now - t_[victim].ms) victim = i;
        }
        found = false;
        return t_[victim];
    }
    size_t used() const { size_t n = 0; for (const auto& e : t_) n += e.hash != 0; return n; }

private:
    HashTime t_[N] = {};
};

constexpr uint32_t kConfirmWindowMs = 15 * 60000UL;
constexpr uint32_t kDbWriteIntervalMs = 15 * 60000UL;
// Sensors send every telegram 3-12 times within a second or two. Copies are not independent
// receptions: they neither confirm a new device nor count in the statistics.
constexpr uint32_t kBurstMs = 3000;

// Hash of model, id and all measured values, without the receive metadata (rssi, mhz, ...).
uint32_t payloadHash(JsonObjectConst telegram);
// Weather-type telegram (has a temperature, humidity, rain, wind or pressure value)?
bool isSensor(JsonObjectConst telegram);

// True for a copy of a telegram that was already seen less than kBurstMs ago.
template <size_t N>
class RepeatFilter {
public:
    bool isRepeat(uint32_t payload, uint32_t now) {
        bool found;
        HashTime& s = table_.lookup(payload, now, found);
        if (found && now - s.ms < kBurstMs) return true;   // time of the first copy is kept
        s.hash = payload;
        s.ms = now;
        return false;
    }

private:
    HashTimeTable<N> table_;
};

// Some sensors send every reading in two protocols: first Nexus-TH, then Bresser-3CH, with the
// same id and channel. Normally the Nexus part wins (decoder priority); if only the Bresser part
// was readable, merge() renames that telegram to Nexus-TH, so it does not become a second device.
// Condition: a reading of that Nexus sensor less than 15 min ago with nearly the same values.
// The same goes for Rubicson-Temperature: about 1 of 256 Nexus telegrams happens to pass its CRC8,
// and the Nexus decoder then leaves it alone. The CRC byte is the humidity, so that is restored.
// Merged telegrams do not extend this window. The caller checks that the Nexus device is stored.
class TwinMerger {
public:
    static constexpr uint32_t kWindowMs = 15 * 60000UL;
    static constexpr float kMaxTempDiff = 1.0f;
    static constexpr float kMaxHumDiff = 5.0f;

    static bool isTwinModel(const char* model);   // may be a wrongly named Nexus telegram

    // Call for every decoded telegram. Returns true if it was renamed.
    bool merge(JsonObject telegram, uint32_t now);

private:
    struct Seen { bool used; int id; int channel; float temp; float hum; uint32_t ms; };
    Seen seen_[8] = {};
};

// Confirmation of new devices. admit() is true for the 2nd sighting of h within the
// window, but not for copies of the same transmission (kBurstMs); the entry is consumed then (the device gets stored and is "known" afterwards).
template <size_t N>
class ConfirmGate {
public:
    bool admit(uint32_t h, uint32_t now) {
        bool found;
        HashTime& s = table_.lookup(h, now, found);
        if (found && now - s.ms < kBurstMs) return false;
        if (found && now - s.ms < kConfirmWindowMs) { s.hash = 0; return true; }
        s.hash = h;
        s.ms = now;
        return false;
    }

private:
    HashTimeTable<N> table_;
};

// Every SQLite write erases LittleFS sectors and stalls both cores during the erase:
// a known device is rewritten at most every 15 min; a device seen for the first time
// (just confirmed) is always written.
template <size_t N>
class WriteThrottle {
public:
    bool due(uint32_t h, uint32_t now, bool known) {
        bool found;
        HashTime& s = table_.lookup(h, now, found);
        if (known && found && now - s.ms <= kDbWriteIntervalMs) return false;
        s.hash = h;
        s.ms = now;
        return true;
    }

private:
    HashTimeTable<N> table_;
};

// ---- receive-profile rotation ------------------------------------------------------
// Home profile <-> alternatives: home, alt1, home, alt2, ... Alternatives that never
// decoded anything here are probed only every Nth round. testOnly profiles never rotate.
class Rotation {
public:
    Rotation(const RxProfile* profiles, int count) : p_(profiles), n_(count) {}

    int home(bool is868) const;
    int nextAlternative(bool is868);              // advances the per-module cursor
    uint32_t dwell(int idx) const { return p_[idx].dwellMs; }

    static constexpr uint32_t kTelegramGraceMs = 3000;   // never cut a telegram in half

    struct Decision {
        int next;      // profile to use (may equal cur)
        bool hold;     // dwell is over but a telegram is being received: decide again later
    };
    // pinned: profile pinned via API (-1 none; ignored if it belongs to the other module),
    // hunt: 868 profile requested by the weather-station hunt (-1 none),
    // busy: the module is receiving a telegram right now.
    Decision decide(bool is868, int cur, uint32_t now, uint32_t startMs, int pinned, int hunt, bool rotation,
                    bool busy);

    static uint8_t probeEvery(const char* id);

private:
    const RxProfile* p_;
    int n_;
    int lastAlt_[2] = {-1, -1};
    uint8_t skipped_[64] = {};
};

}  // namespace rflogic
