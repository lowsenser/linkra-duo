// Host test for src/rf/capture_logic.cpp (train building, noise floor, FSK framing).
// Build: see scripts/run_tests.sh
#include "../src/rf/capture_logic.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

using namespace capture;

struct Train { std::vector<int> p, g; uint32_t total; };

static Train build(std::vector<std::pair<int, uint32_t>> seg, const CaptureParams& cp, unsigned maxPairs = 64) {
    std::vector<uint8_t> lv; std::vector<uint32_t> du;
    for (auto& s : seg) { lv.push_back((uint8_t)s.first); du.push_back(s.second); }
    std::vector<int> p(maxPairs), g(maxPairs);
    Train t;
    const unsigned n = buildTrain(lv.data(), du.data(), (unsigned)lv.size(), cp, p.data(), g.data(), maxPairs, 10000, t.total);
    t.p.assign(p.begin(), p.begin() + n);
    t.g.assign(g.begin(), g.begin() + n);
    return t;
}

static CaptureParams ook() { CaptureParams c; c.ook = true; c.minPulseUs = 50; c.foldHighUs = 150; return c; }
static CaptureParams fsk() { CaptureParams c; c.ook = false; c.minPulseUs = 30; c.foldHighUs = 0; return c; }

static void testParams() {
    const RxProfile& home433 = RX_PROFILES[0];   // ook433-92
    auto c = paramsFor(home433);
    CHECK(c.ook && c.minPulseUs == 50 && c.foldHighUs == 150 && c.idleUs == 10000 && c.levelGate == 2);
    for (int i = 0; i < RX_PROFILE_COUNT; i++) {
        if (std::strcmp(RX_PROFILES[i].id, "fsk868-17k")) continue;
        c = paramsFor(RX_PROFILES[i]);
        CHECK(!c.ook && c.minPulseUs == 30 && c.foldHighUs == 0 && c.idleUs == 3000);
    }
}

static void testBuild() {
    // simple OOK: leading gap dropped, pulses/gaps alternate, trailing pulse gets the idle gap
    auto t = build({{0, 900}, {1, 500}, {0, 1000}, {1, 500}, {0, 2000}, {1, 500}}, ook());
    CHECK(t.p == (std::vector<int>{500, 500, 500}));
    CHECK(t.g == (std::vector<int>{1000, 2000, 10000}));
    CHECK(t.total == 500 + 1000 + 500 + 2000 + 500);
    // isolated 80 us spike inside a long gap is folded (OOK)
    t = build({{1, 500}, {0, 900}, {1, 80}, {0, 900}, {1, 500}, {0, 1000}}, ook());
    CHECK(t.p == (std::vector<int>{500, 500}));
    CHECK(t.g == (std::vector<int>{1880, 1000}));
    // Schrader-like 120 us pulses with pulse-length gaps stay intact
    t = build({{1, 120}, {0, 120}, {1, 120}, {0, 240}, {1, 120}, {0, 120}}, ook());
    CHECK(t.p.size() == 3 && t.p[0] == 120);
    // FSK: never folded, glitches below 30 us merged into the previous segment
    t = build({{1, 60}, {0, 58}, {1, 20}, {0, 58}, {1, 60}, {0, 60}}, fsk());
    CHECK(t.p == (std::vector<int>{60, 60}));
    CHECK(t.g == (std::vector<int>{136, 60}));
    t = build({{1, 60}, {0, 400}, {1, 80}, {0, 400}}, fsk());
    CHECK(t.p.size() == 2);                        // the 80 us pulse survives in FSK
    // capacity limit
    std::vector<std::pair<int, uint32_t>> many;
    for (int i = 0; i < 100; i++) { many.push_back({1, 300}); many.push_back({0, 300}); }
    t = build(many, ook(), 16);
    CHECK(t.p.size() == 16);
    // empty and gap-only input
    CHECK(build({}, ook()).p.empty());
    CHECK(build({{0, 5000}}, ook()).p.empty());
}

static void testNoise() {
    NoiseTracker n;
    n.setDelta(6);
    CHECK(n.threshold() == NoiseTracker::kStartThreshold);
    bool updated = false;
    for (int i = 0; i <= NoiseTracker::kSamples; i++) updated |= n.sample(i % 2 ? -100 : -96, i % 10 == 0);
    CHECK(updated && n.bootstrapped());
    CHECK(n.average() == -98 || n.average() == -97);
    CHECK(n.threshold() == n.average() + 6);
    // after the bootstrap, samples while receiving are not averaged
    for (int i = 0; i <= NoiseTracker::kSamples * 2; i++) n.sample(-50, true);
    CHECK(n.average() <= -96);
    for (int i = 0; i <= NoiseTracker::kSamples; i++) n.sample(-90, false);
    CHECK(n.average() == -90);
    n.setDelta(12);
    CHECK(n.threshold() == -78);
}

static void testFramer() {
    CaptureParams cp = fsk();
    CarrierFramer f;
    const int thr = -90;
    CHECK(f.tick(0, -100, thr, cp) == CarrierFramer::Event::None);
    CHECK(f.tick(1000, -80, thr, cp) == CarrierFramer::Event::Start);
    CHECK(f.active() && f.startUs() == 1000);
    CHECK(f.tick(2000, -70, thr, cp) == CarrierFramer::Event::None);
    CHECK(f.tick(3000, -95, thr, cp) == CarrierFramer::Event::None);   // short dip: hold
    CHECK(f.tick(4000, -95, thr, cp) == CarrierFramer::Event::None);
    CHECK(f.tick(5000, -95, thr, cp) == CarrierFramer::Event::End);    // 3 ms below threshold
    CHECK(f.endUs() == 2000 && f.peak() == -70 && !f.active());
    // abort after 250 ms of carrier
    CHECK(f.tick(10000, -80, thr, cp) == CarrierFramer::Event::Start);
    CarrierFramer::Event e = CarrierFramer::Event::None;
    for (uint32_t t = 11000; t < 300000 && e == CarrierFramer::Event::None; t += 1000) e = f.tick(t, -80, thr, cp);
    CHECK(e == CarrierFramer::Event::Abort && !f.active());
    // wrap-around of the microsecond clock
    CarrierFramer w;
    CHECK(w.tick(0xFFFFF800u, -80, thr, cp) == CarrierFramer::Event::Start);
    CHECK(w.tick(0x00000100u, -95, thr, cp) == CarrierFramer::Event::None);   // 2.3 ms later
    CHECK(w.tick(0x00000C00u, -95, thr, cp) == CarrierFramer::Event::End);
}

static void testSquelch() {
    Squelch s;
    CHECK(s.update(3, 1000) == 0);                 // normal noise: nothing happens
    CHECK(s.update(20, 2000) == 2);                // flood: +2 dB per second
    CHECK(s.update(20, 3000) == 4);
    for (uint32_t t = 4000; t < 20000; t += 1000) s.update(50, t);
    CHECK(s.db() == Squelch::kMaxDb);              // capped
    CHECK(s.update(0, 25000) == Squelch::kMaxDb);  // quiet, but hold time not over
    CHECK(s.update(0, 49000) == Squelch::kMaxDb - 1);   // 30 s after the last raise: -1 dB
    CHECK(s.update(0, 52000) == Squelch::kMaxDb - 1);   // at most 1 dB per 10 s
    CHECK(s.update(0, 59000) == Squelch::kMaxDb - 2);
    CHECK(s.update(4, 70000) == Squelch::kMaxDb - 2);   // between low and high: keep
    Squelch q;
    q.restore({5, false, 0, 0}, 0);                 // value learned earlier for this profile
    CHECK(q.update(0, 1000) == 5);                  // restored value is kept for a while
    CHECK(q.update(0, 11000) == 4);                 // then lowered like any other
    // visits of 6 s: quiet time adds up over the visits, the time in between does not count
    Squelch v;
    v.restore({5, false, 0, 0}, 100000);
    CHECK(v.update(0, 106000) == 5);
    const Squelch::State st = v.save(106000);
    v.restore(st, 900000);
    CHECK(v.update(0, 901000) == 5);
    CHECK(v.update(0, 905000) == 4);
    // limits per profile: higher rate limit, lower cap
    Squelch h;
    h.setLimits(20, 12);
    CHECK(h.update(15, 1000) == 0 && h.update(21, 2000) == 2);
    Squelch m;
    m.setLimits(6, 3);
    m.update(50, 1000);
    CHECK(m.update(50, 2000) == 3);
    m.restore({9, false, 0, 0}, 3000);
    CHECK(m.db() == 3);
    for (const RxProfile& p : RX_PROFILES) {
        const CaptureParams c = paramsFor(p);
        CHECK(c.squelchHigh == 6 && c.squelchMax == 12 && c.squelchSlot == 0);
    }
    q.set(-3);
    CHECK(q.db() == 0);
}

static void testGate() {
    CHECK(levelPass(-80, -90, 2));
    CHECK(!levelPass(-95, -90, 2));
    CHECK(levelPass(-95, -90, 1));
    CHECK(levelPass(-95, -90, 0));
}

int main() {
    testParams();
    testBuild();
    testNoise();
    testFramer();
    testSquelch();
    testGate();
    if (failures) { std::printf("%d Fehler\n", failures); return 1; }
    std::printf("rf_capture: alle Tests ok\n");
    return 0;
}
