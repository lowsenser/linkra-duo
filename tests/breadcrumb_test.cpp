// Host test of the breadcrumb trail (src/core/breadcrumb_logic).
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "../src/core/breadcrumb_logic.h"

using namespace crumb;

static bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

int main() {
    static Trail t;

    // Garbage RTC memory after a power cut: never trusted.
    memset(&t, 0xA5, sizeof t);
    assert(t.json() == "{\"valid\":false}");

    // Garbage with the right magic (partial overwrite): no crash, indexes clamped.
    t.magic = kMagic;
    const std::string g = t.json();
    assert(has(g, "\"valid\":true"));

    t.reset();
    assert(t.json() == "{\"valid\":true,\"events\":0,\"uptime_ms\":0,\"cores\":[],\"slots\":[],\"history\":[[],[]]}");

    // marks: latest per slot and per core, no history
    t.mark(SlotCapture, StepCapRssi, 0, 0, 1000);
    t.mark(SlotCapture, StepCapDrain, 1, 0, 1001);
    t.mark(SlotIsrRmt433, StepIsrEnter, 0, 0, 1002);
    t.mark(SlotDecoder, StepDecRun, 120, 1, 990);
    std::string j = t.json();
    assert(has(j, "\"events\":0"));
    assert(has(j, "{\"slot\":\"rfCapture\",\"step\":\"cap.drain\",\"arg\":1,\"core\":0"));
    assert(has(j, "{\"slot\":\"isrRmt433\",\"step\":\"isr.enter\",\"arg\":0,\"core\":0,\"t_ms\":1026,\"age_ms\":0}"));
    assert(has(j, "\"step\":\"dec.run\",\"arg\":120,\"core\":1,\"t_ms\":1013,\"age_ms\":12}"));
    assert(has(j, "\"history\":[[],[]]"));
    // per-core latest: core 0 = ISR, core 1 = decoder
    const size_t cores = j.find("\"cores\":[");
    const size_t slots = j.find("\"slots\":[");
    const std::string c = j.substr(cores, slots - cores);
    assert(has(c, "isrRmt433") && has(c, "rfDecoder") && !has(c, "rfCapture"));

    // events: history per core, oldest first, wraps after kRing
    t.reset();
    const uint32_t tag = tagOf("rfProfiles");
    for (uint32_t i = 0; i < kRing + 5; i++) t.event(SlotProfiles, StepProfApply, i, 1, 100 + i, tag);
    t.event(SlotFlash, StepFlashErase, 0x320000, 0, 500, tagOf("rfPipe"));
    j = t.json();
    assert(has(j, "\"events\":54"));
    const size_t h1 = j.find("],[{");   // start of core-1 history
    assert(h1 != std::string::npos);
    const std::string core1 = j.substr(h1);
    // oldest kept is #5, newest #52
    assert(core1.find("\"arg\":5,") < core1.find("\"arg\":52,"));
    assert(!has(core1, "\"arg\":4,"));
    assert(has(core1, "\"task\":\"rfPr\""));
    assert(has(j, "\"step\":\"flash.erase\",\"arg\":3276800,\"core\":0"));
    assert(has(j, "\"task\":\"rfPi\""));

    // out-of-range slot ignored, odd core folded
    t.mark(SlotCount, StepRun, 0, 0, 600);
    t.mark(SlotLoop, StepLoopTick, 0, 7, 601);
    j = t.json();
    assert(has(j, "\"slot\":\"loopTask\",\"step\":\"loop.tick\",\"arg\":0,\"core\":1"));
    assert(stepName(255)[0] == '?' && slotName(200)[0] == '?');

    // flash cache-off window: osStart without osEnd stays visible as the slot's latest step
    t.reset();
    t.mark(SlotFlashOs, StepFlashOsStart, 7, 1, 700);
    j = t.json();
    assert(has(j, "{\"slot\":\"flashOs\",\"step\":\"flash.osStart\",\"arg\":7,\"core\":1"));
    t.mark(SlotFlashOs, StepFlashOsEnd, 7, 1, 702);
    assert(has(t.json(), "\"step\":\"flash.osEnd\",\"arg\":7"));

    // fixed numbers used by the decoder library hook (signalDecoder.cpp)
    static_assert(SlotDecoder == 2 && StepWait == 1 && StepDecRun == 27 && StepDecCallback == 28, "lib hook");

    // names table complete
    for (int i = 0; i < StepCount; i++) assert(stepName(i) && stepName(i)[0] != '?');
    for (int i = 0; i < SlotCount; i++) assert(slotName(i) && slotName(i)[0] != '?');

    printf("breadcrumb_test: OK\n");
    return 0;
}
