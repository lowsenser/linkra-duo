#include "rf_logic.h"

#include <cmath>
#include <cstring>

namespace rflogic {

const char* implausibleField(JsonObjectConst telegram) {
    for (JsonPairConst kv : telegram) {
        const char* k = kv.key().c_str();
        if (!kv.value().is<float>()) continue;
        const float v = kv.value().as<float>();
        const size_t n = strlen(k);
        if (strncmp(k, "temperature", 11) == 0 && n > 2 && strcmp(k + n - 2, "_C") == 0) {
            if (v < -50 || v > 85) return k;
        } else if (strncmp(k, "temperature", 11) == 0 && n > 2 && strcmp(k + n - 2, "_F") == 0) {
            if (v < -58 || v > 185) return k;
        } else if (strncmp(k, "humidity", 8) == 0) {
            if (v < 0 || v > 100) return k;
        } else if (strcmp(k, "pressure_hPa") == 0) {
            if (v < 850 || v > 1100) return k;
        } else if (strncmp(k, "wind_", 5) == 0 && strstr(k, "_m_s")) {
            if (v < 0 || v > 75) return k;
        } else if (strncmp(k, "wind_", 5) == 0 && strstr(k, "_km_h")) {
            if (v < 0 || v > 270) return k;
        }
    }
    return nullptr;
}

std::string deviceKey(const char* model, JsonVariantConst id) {
    std::string key = model ? model : "";
    if (id.is<const char*>()) key += std::string("_") + id.as<const char*>();
    else if (!id.isNull()) key += "_" + std::to_string(id.as<long long>());
    return key;
}

static bool startsWith(const char* s, const char* prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

bool isSensor(JsonObjectConst telegram) {
    for (JsonPairConst kv : telegram) {
        const char* k = kv.key().c_str();
        for (const char* p : {"temperature", "humidity", "rain", "wind_", "pressure_"})
            if (startsWith(k, p)) return true;
    }
    return false;
}

uint32_t payloadHash(JsonObjectConst telegram) {
    std::string all;
    for (JsonPairConst kv : telegram) {
        const char* k = kv.key().c_str();
        bool meta = false;
        for (const char* p : {"rssi", "snr", "noise", "duration", "pulses", "mhz", "freq", "freq1", "freq2", "time",
                              "time_ms", "protocol", "mod", "band"})
            meta |= strcmp(k, p) == 0;
        if (meta) continue;
        std::string v;
        serializeJson(kv.value(), v);
        all += k;
        all += '=';
        all += v;
        all += ';';
    }
    return keyHash(all);
}

// Checksum byte of a Rubicson telegram, rebuilt from its values (layout: rubicson.c). In a Nexus
// telegram the same byte is the humidity.
static uint8_t rubicsonCrc(JsonObjectConst t) {
    const int temp = (int)std::lround(t["temperature_C"].as<float>() * 10.0f);
    const uint8_t b[4] = {(uint8_t)t["id"].as<int>(),
                          (uint8_t)((t["battery_ok"].as<int>() ? 0x80 : 0) | ((t["channel"].as<int>() - 1) & 3) << 4 |
                                    ((temp >> 8) & 0x0F)),
                          (uint8_t)(temp & 0xFF), 0xF0};
    uint8_t crc = 0x6C;
    for (uint8_t v : b) {
        crc ^= v;
        for (int i = 0; i < 8; i++) crc = crc & 0x80 ? (uint8_t)(crc << 1 ^ 0x31) : (uint8_t)(crc << 1);
    }
    return crc;
}

bool TwinMerger::isTwinModel(const char* model) {
    return strcmp(model, "Bresser-3CH") == 0 || strcmp(model, "Rubicson-Temperature") == 0;
}

bool TwinMerger::merge(JsonObject telegram, uint32_t now) {
    const char* model = telegram["model"] | "";
    const bool nexus = strcmp(model, "Nexus-TH") == 0;
    const bool rubicson = strcmp(model, "Rubicson-Temperature") == 0;
    if (!nexus && !rubicson && strcmp(model, "Bresser-3CH") != 0) return false;
    if (!telegram["id"].is<int>() || !telegram["channel"].is<int>() || !telegram["temperature_C"].is<float>() ||
        (!rubicson && !telegram["humidity"].is<float>()))
        return false;
    const Seen cur = {true, telegram["id"].as<int>(), telegram["channel"].as<int>(),
                      telegram["temperature_C"].as<float>(),
                      rubicson ? (float)rubicsonCrc(telegram) : telegram["humidity"].as<float>(), now};

    Seen* slot = nullptr;
    for (Seen& s : seen_)
        if (s.used && s.id == cur.id && s.channel == cur.channel) slot = &s;

    if (nexus) {
        if (!slot) {   // free slot, else the oldest one
            slot = &seen_[0];
            for (Seen& s : seen_) {
                if (!s.used) { slot = &s; break; }
                if (now - s.ms > now - slot->ms) slot = &s;
            }
        }
        *slot = cur;
        return false;
    }
    if (!slot || now - slot->ms >= kWindowMs || std::fabs(cur.temp - slot->temp) > kMaxTempDiff ||
        std::fabs(cur.hum - slot->hum) > kMaxHumDiff)
        return false;
    telegram["model"] = "Nexus-TH";
    telegram.remove("mic");   // checksum of the other protocol, Nexus has none
    if (rubicson) telegram["humidity"] = (int)cur.hum;
    return true;
}

uint32_t keyHash(const char* s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
    return h ? h : 1;
}

uint8_t Rotation::probeEvery(const char* id) {
    return (strcmp(id, "fsk868-8k") == 0 || strcmp(id, "ook868") == 0) ? 4 : 1;
}

int Rotation::home(bool is868) const {
    for (int i = 0; i < n_; i++)
        if (p_[i].is868 == is868 && p_[i].home) return i;
    return -1;
}

int Rotation::nextAlternative(bool is868) {
    const int m = is868 ? 1 : 0;
    for (int step = 1; step <= n_; step++) {
        const int i = (lastAlt_[m] + step + n_) % n_;
        if (p_[i].is868 != is868 || p_[i].home || p_[i].testOnly) continue;
        if (i < (int)sizeof(skipped_) && ++skipped_[i] < probeEvery(p_[i].id)) continue;
        if (i < (int)sizeof(skipped_)) skipped_[i] = 0;
        lastAlt_[m] = i;
        return i;
    }
    return home(is868);
}

Rotation::Decision Rotation::decide(bool is868, int cur, uint32_t now, uint32_t startMs, int pinned, int hunt,
                                    bool rotation, bool busy) {
    if (pinned >= 0 && pinned < n_ && p_[pinned].is868 == is868) return {pinned, false};
    if (hunt >= 0) return {hunt, false};
    if (!rotation) return {home(is868), false};
    if (cur >= 0 && now - startMs < dwell(cur)) return {cur, false};
    if (busy && cur >= 0 && now - startMs < dwell(cur) + kTelegramGraceMs) return {cur, true};
    return {(cur >= 0 && p_[cur].home) ? nextAlternative(is868) : home(is868), false};
}

}  // namespace rflogic
