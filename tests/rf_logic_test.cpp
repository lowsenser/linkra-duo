// Host test for src/rf/rf_logic.cpp (plausibility, device key, hash tables,
// confirmation rule, DB write throttle, receive-profile rotation with the real table).
// Build: see scripts/run_tests.sh
#include "../src/rf/rf_logic.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

using namespace rflogic;

static const char* implausible(const char* json) {
    static JsonDocument d;
    d.clear();
    deserializeJson(d, json);
    return implausibleField(d.as<JsonObjectConst>());
}

static void testPlausibility() {
    CHECK(!implausible(R"({"model":"Nexus-TH","temperature_C":21.5,"humidity":55})"));
    CHECK(!implausible(R"({"temperature_C":-50,"humidity":0,"pressure_hPa":850})"));
    CHECK(!implausible(R"({"temperature_C":85,"humidity":100,"pressure_hPa":1100})"));
    CHECK(!strcmp(implausible(R"({"temperature_C":160.2})"), "temperature_C"));
    CHECK(!strcmp(implausible(R"({"temperature_1_C":-60})"), "temperature_1_C"));
    CHECK(!strcmp(implausible(R"({"temperature_F":200})"), "temperature_F"));
    CHECK(!strcmp(implausible(R"({"humidity":205})"), "humidity"));
    CHECK(!strcmp(implausible(R"({"humidity_2":-1})"), "humidity_2"));
    CHECK(!strcmp(implausible(R"({"pressure_hPa":4100})"), "pressure_hPa"));
    CHECK(!strcmp(implausible(R"({"wind_avg_m_s":80})"), "wind_avg_m_s"));
    CHECK(!strcmp(implausible(R"({"wind_max_km_h":300})"), "wind_max_km_h"));
    CHECK(!implausible(R"({"wind_dir_deg":350,"rain_mm":9999,"id":123456})"));   // unchecked fields
    CHECK(!implausible(R"({"temperature_C":"warm"})"));                           // not a number
}

static std::string key(const char* json) {
    JsonDocument d;
    deserializeJson(d, json);
    return deviceKey(d["model"] | "", d["id"]);
}

static void testDeviceKey() {
    CHECK(key(R"({"model":"Nexus-TH","id":160})") == "Nexus-TH_160");
    CHECK(key(R"({"model":"Elster","id":"A1B2"})") == "Elster_A1B2");
    CHECK(key(R"({"model":"Somfy-RTS"})") == "Somfy-RTS");
    CHECK(key(R"({"model":"Big","id":4294967296})") == "Big_4294967296");
    CHECK(key(R"({"model":"Neg","id":-5})") == "Neg_-5");
    CHECK(keyHash("") != 0);
    CHECK(keyHash(std::string("Nexus-TH_160")) == keyHash("Nexus-TH_160", 12));
    CHECK(keyHash("a", 1) != keyHash("b", 1));
}

static void testTable() {
    HashTimeTable<4> t;
    bool found;
    for (uint32_t h = 1; h <= 4; h++) { auto& s = t.lookup(h, h * 10, found); CHECK(!found); s = {h, h * 10}; }
    CHECK(t.used() == 4);
    t.lookup(3, 100, found);
    CHECK(found);
    // full: a new key gets the oldest slot (hash 1, ms 10)
    auto& v = t.lookup(99, 100, found);
    CHECK(!found && v.hash == 1);
    v = {99, 100};
    t.lookup(1, 100, found);
    CHECK(!found);
    // timestamps across the millis() wrap-around
    HashTimeTable<2> w;
    w.lookup(7, 0xFFFFFF00u, found) = {7, 0xFFFFFF00u};
    w.lookup(8, 0x00000100u, found) = {8, 0x00000100u};
    CHECK(w.lookup(9, 0x00000200u, found).hash == 7);   // 7 is older despite the larger value
}

static void testConfirm() {
    ConfirmGate<256> g;
    const uint32_t a = keyHash(std::string("Nexus-TH_160")), b = keyHash(std::string("Skylink_77"));
    CHECK(!g.admit(a, 1000));                    // first sighting: not yet
    CHECK(g.admit(a, 1000 + 60000));             // second within 15 min: confirmed
    CHECK(!g.admit(a, 1000 + 120000));           // entry consumed (DB knows it from now on)
    CHECK(!g.admit(b, 0));
    CHECK(!g.admit(b, kConfirmWindowMs));        // exactly 15 min later: too late, restarts
    CHECK(g.admit(b, kConfirmWindowMs + 60000)); // ... and confirms within the new window
    // a phantom flood (random ids) must not push out a pending real sensor for ever
    ConfirmGate<8> small;
    CHECK(!small.admit(a, 0));
    for (uint32_t i = 0; i < 7; i++) CHECK(!small.admit(0x1000 + i, 10));
    CHECK(small.admit(a, kBurstMs));             // still there: table had room
    // copies of the same transmission do not confirm
    ConfirmGate<8> c;
    CHECK(!c.admit(a, 1000));
    CHECK(!c.admit(a, 1200));
    CHECK(!c.admit(a, 1000 + kBurstMs - 1));
    CHECK(c.admit(a, 61000));
}

static void testRepeats() {
    JsonDocument x, y, z, remote;
    deserializeJson(x, R"({"model":"inFactory-TH","id":1,"channel":1,"temperature_C":14.8,"humidity":76,"rssi":-80,"duration":100})");
    deserializeJson(y, R"({"model":"inFactory-TH","id":1,"channel":1,"temperature_C":14.8,"humidity":76,"rssi":-83,"duration":120})");
    deserializeJson(z, R"({"model":"inFactory-TH","id":1,"channel":2,"temperature_C":14.8,"humidity":76,"rssi":-80,"duration":100})");
    deserializeJson(remote, R"({"model":"Generic-Remote","id":7,"cmd":3})");
    CHECK(payloadHash(x.as<JsonObjectConst>()) == payloadHash(y.as<JsonObjectConst>()));
    CHECK(payloadHash(x.as<JsonObjectConst>()) != payloadHash(z.as<JsonObjectConst>()));
    JsonDocument m1, m2;                         // "mode"/"timer" are data, not receive metadata
    deserializeJson(m1, R"({"model":"Watts","temperature_C":20,"mode":1,"timer":0})");
    deserializeJson(m2, R"({"model":"Watts","temperature_C":20,"mode":2,"timer":0})");
    CHECK(payloadHash(m1.as<JsonObjectConst>()) != payloadHash(m2.as<JsonObjectConst>()));
    CHECK(isSensor(x.as<JsonObjectConst>()));
    CHECK(!isSensor(remote.as<JsonObjectConst>()));
    RepeatFilter<8> f;
    const uint32_t h = payloadHash(x.as<JsonObjectConst>());
    CHECK(!f.isRepeat(h, 1000));
    CHECK(f.isRepeat(h, 1100));
    CHECK(f.isRepeat(h, 3999));
    CHECK(!f.isRepeat(h, 4000));                 // same values in the next transmission count again
}

static void testThrottle() {
    WriteThrottle<4> w;
    const uint32_t h = 42;
    CHECK(w.due(h, 0, false));                   // new device: always written
    CHECK(w.due(h, 1000, false));                // still unknown to the DB: written again
    CHECK(!w.due(h, 2000, true));                // known, written 1 s ago
    CHECK(!w.due(h, 1000 + kDbWriteIntervalMs, true));
    CHECK(w.due(h, 1001 + kDbWriteIntervalMs, true));
    CHECK(w.due(77, 5, true));                   // known but no entry (e.g. after reboot): write
}

static int idx(const char* id) {
    for (int i = 0; i < RX_PROFILE_COUNT; i++) if (!strcmp(RX_PROFILES[i].id, id)) return i;
    return -1;
}

static void testRotation() {
    Rotation r(RX_PROFILES, RX_PROFILE_COUNT);
    const int h433 = r.home(false), h868 = r.home(true);
    CHECK(h433 == idx("ook433-92"));
    CHECK(h868 == idx("fsk868-17k"));

    // 433: home and alternatives alternate; testOnly profiles (ook433-wide, fsk433-20k,
    // tune433, xtest-*) never rotate. The 433 alternatives are ook433-42 and ook433-92w.
    std::vector<std::string> seq;
    int cur = h433;
    uint32_t start = 0, now = 0;
    for (int i = 0; i < 12; i++) {
        now = start + r.dwell(cur);
        const auto d = r.decide(false, cur, now, start, -1, -1, true, false);
        CHECK(!d.hold);
        cur = d.next;
        start = now;
        seq.push_back(RX_PROFILES[cur].id);
        CHECK(!RX_PROFILES[cur].testOnly && !RX_PROFILES[cur].is868);
    }
    uint32_t tHome = 0, tWide = 0;   // both 433.92 profiles get the same time
    for (const auto& s : seq) {
        if (s == "ook433-92") tHome += r.dwell(idx(s.c_str()));
        if (s == "ook433-92w") tWide += r.dwell(idx(s.c_str()));
    }
    CHECK(tHome == tWide);
    for (size_t i = 0; i < seq.size(); i++) CHECK(seq[i] == (i % 2 ? "ook433-92" : i % 4 == 0 ? "ook433-42" : "ook433-92w"));

    // 868: fsk868-8k and ook868 only every 4th round, wM-Bus every round
    int n8k = 0, nOok = 0, nWmbus = 0;
    cur = h868; start = 0;
    for (int i = 0; i < 48; i++) {
        now = start + r.dwell(cur);
        cur = r.decide(true, cur, now, start, -1, -1, true, false).next;
        start = now;
        CHECK(RX_PROFILES[cur].is868 && !RX_PROFILES[cur].testOnly);
        const std::string id = RX_PROFILES[cur].id;
        n8k += id == "fsk868-8k"; nOok += id == "ook868"; nWmbus += id == "wmbus-t1c1";
    }
    CHECK(nWmbus > n8k * 2 && nWmbus > nOok * 2);
    CHECK(n8k >= 1 && nOok >= 1);

    // before the dwell ends nothing changes
    auto d = r.decide(false, h433, 1000, 0, -1, -1, true, false);
    CHECK(d.next == h433 && !d.hold);
    // dwell over but a telegram is running: hold, at most 3 s
    const uint32_t dw = r.dwell(h433);
    d = r.decide(false, h433, dw + 100, 0, -1, -1, true, true);
    CHECK(d.next == h433 && d.hold);
    d = r.decide(false, h433, dw + Rotation::kTelegramGraceMs, 0, -1, -1, true, true);
    CHECK(d.next != h433 && !d.hold);

    // pinned profile wins on its own module only
    const int wref = idx("wmbus-ref");
    CHECK(r.decide(true, h868, 10, 0, wref, -1, true, false).next == wref);
    CHECK(r.decide(false, h433, 10, 0, wref, -1, true, false).next == h433);
    // weather-station hunt owns the 868 module
    CHECK(r.decide(true, h868, 10, 0, -1, idx("ook868"), true, false).next == idx("ook868"));
    // rotation off: back home
    CHECK(r.decide(false, idx("fsk433-20k"), 10, 0, -1, -1, false, false).next == h433);
    // no profile yet: start
    CHECK(r.decide(true, -1, 0, 0, -1, -1, true, false).next >= 0);
}

static std::string twin(TwinMerger& t, const char* model, int id, int ch, float temp, int hum, uint32_t now) {
    JsonDocument d;
    d["model"] = model; d["id"] = id; d["channel"] = ch; d["temperature_C"] = temp; d["humidity"] = hum;
    d["mic"] = "CHECKSUM";
    const bool merged = t.merge(d.as<JsonObject>(), now);
    CHECK(merged == d["mic"].isNull());
    return d["model"].as<std::string>();
}

static void testTwins() {
    const char *N = "Nexus-TH", *B = "Bresser-3CH";
    const uint32_t min = 60000;
    TwinMerger t;
    CHECK(twin(t, B, 33, 1, 10.9f, 85, 0) == B);                   // no Nexus reading known
    CHECK(twin(t, N, 33, 1, 10.9f, 85, 1 * min) == N);
    CHECK(twin(t, B, 33, 1, 10.9f, 85, 1 * min + 600) == N);
    CHECK(twin(t, B, 33, 1, 11.4f, 88, 3 * min) == N);
    CHECK(twin(t, B, 34, 1, 10.9f, 85, 3 * min) == B);             // other id, channel or values
    CHECK(twin(t, B, 33, 2, 10.9f, 85, 3 * min) == B);
    CHECK(twin(t, B, 33, 1, 14.0f, 88, 3 * min) == B);
    CHECK(twin(t, B, 33, 1, 11.4f, 60, 3 * min) == B);
    CHECK(twin(t, B, 33, 1, 11.4f, 88, 15 * min) == N);
    CHECK(twin(t, B, 33, 1, 11.4f, 88, 16 * min) == B);            // only Nexus readings count for the window
    CHECK(twin(t, "Rubicson-Temperature", 33, 1, 11.4f, 88, 17 * min) == "Rubicson-Temperature");

    // Nexus telegram that passes the Rubicson CRC by chance (the CRC byte is the humidity)
    for (float temp : {21.4f, -3.7f}) {
        const int raw = (int)std::lround(temp * 10);
        const uint8_t head[4] = {33, (uint8_t)(0x80 | 0x10 | ((raw >> 8) & 0x0F)), (uint8_t)raw, 0xF0};
        int hum = -1;   // the byte that brings the CRC over the whole telegram to 0
        for (int h = 0; h < 256; h++) {
            uint8_t crc = 0x6C;
            for (int i = 0; i < 5; i++) {
                crc ^= i < 4 ? head[i] : (uint8_t)h;
                for (int k = 0; k < 8; k++) crc = crc & 0x80 ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
            }
            if (!crc) hum = h;
        }
        auto rubicson = [&](TwinMerger& m, uint32_t now) {
            JsonDocument d;
            d["model"] = "Rubicson-Temperature"; d["id"] = 33; d["channel"] = 2; d["battery_ok"] = 1;
            d["temperature_C"] = temp; d["mic"] = "CRC";
            const bool merged = m.merge(d.as<JsonObject>(), now);
            CHECK(merged == (d["model"] == N) && merged == d["mic"].isNull());
            CHECK(!merged || d["humidity"].as<int>() == hum);
            return merged;
        };
        TwinMerger r;
        CHECK(!rubicson(r, 0));                                    // no Nexus sensor known
        twin(r, N, 33, 2, temp, hum + 20, min);
        CHECK(!rubicson(r, 2 * min));                              // a real Rubicson: the CRC is no humidity
        twin(r, N, 33, 2, temp + 0.3f, hum - 2, 3 * min);
        CHECK(rubicson(r, 4 * min));
    }

    // millis() wraps around
    CHECK(twin(t, N, 40, 1, 5, 50, 0xFFFFFF00u) == N);
    CHECK(twin(t, B, 40, 1, 5, 50, 1000) == N);

    // table full: the oldest entry is replaced
    TwinMerger f;
    for (int i = 0; i < 9; i++) twin(f, N, 100 + i, 1, 20, 50, 1000 + i);
    CHECK(twin(f, B, 100, 1, 20, 50, 2000) == B);
    CHECK(twin(f, B, 101, 1, 20, 50, 2000) == N && twin(f, B, 108, 1, 20, 50, 2000) == N);

    // telegram without values is left alone
    JsonDocument d;
    d["model"] = B;
    CHECK(!t.merge(d.as<JsonObject>(), 0) && d["model"] == B);
}

int main() {
    testTwins();
    testPlausibility();
    testDeviceKey();
    testTable();
    testConfirm();
    testRepeats();
    testThrottle();
    testRotation();
    if (failures) { std::printf("%d Fehler\n", failures); return 1; }
    std::printf("rf_logic: alle Tests ok\n");
    return 0;
}
