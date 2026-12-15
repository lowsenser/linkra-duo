#pragma once
// Signal pipeline: every decoded (or classified) telegram of both radios – rtl_433
// decoder and wM-Bus – goes through one queue to the "rfPipe" task, which applies
// the plausibility filter and the confirmation rule (rf_logic), stores devices,
// publishes to MQTT and the web UI (SSE) and feeds the hunt and profile statistics.
// Flash writes (SQLite) therefore never run in the decoder or a receive task.
#include <Arduino.h>

#include "rf_types.h"
#include "rtl_433_decoder.h"

class SignalPipeline {
public:
    // called for every result: profile index, decoded (true) or only classified
    typedef void (*ResultHook)(int profile, bool decoded, uint32_t nowMs);

    void begin(ResultHook hook);
    // Copies the JSON (PSRAM) and queues it; never blocks.
    void submit(const char* json, const RxMeta& meta);

    struct Stats {
        uint32_t decoded[2] = {0, 0};     // per radio
        uint32_t classified[2] = {0, 0};
        uint32_t implausible = 0;
        uint32_t unconfirmed = 0;
        uint32_t repeats = 0;             // further copies of a sensor telegram (not counted as decoded)
        uint32_t drops = 0;               // queue full / no memory
        char implausibleLast[64] = "";
    } stats;

private:
    struct Item { char* json; RxMeta meta; };
    static void taskFunc(void* arg);
    void process(char* json, const RxMeta& meta);

    QueueHandle_t queue_ = nullptr;
    ResultHook hook_ = nullptr;
};
