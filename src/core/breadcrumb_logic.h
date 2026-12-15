#pragma once
// Breadcrumb trail ("Wegpunktschreiber"): what each task / ISR was doing last.
//
// The trail lives in RTC memory on the device (survives a watchdog or panic reset,
// not a power cut). It answers the question a core dump cannot answer when the CPU
// locks up hard and the panic handler never runs (int_wdt without dump):
//   - last[slot]   : the latest step of every task / ISR (overwritten, never scrolls)
//   - byCore[core] : the latest step written on each CPU core
//   - ring[core]   : the last kRing rare events per core (profile switch, flash write…)
// Arduino-free; the device wrapper (breadcrumb.h) masks interrupts around writes.
#include <stdint.h>
#include <string>

namespace crumb {

enum Slot : uint8_t {
    SlotCapture,     // rfCapture task
    SlotProfiles,    // rfProfiles task (scheduler, scan)
    SlotDecoder,     // rfDecoder task
    SlotPipe,        // rfPipe task
    SlotWmbus,       // wmbus task
    SlotMqtt,        // mqttPub task
    SlotLoop,        // loopTask (supervisor)
    SlotFlash,       // any task writing/erasing flash
    SlotIsrRmt433,   // RMT receive ISR 433
    SlotIsrRmt868,   // RMT receive ISR 868
    SlotIsrWmbus,    // wM-Bus FIFO ISR
    SlotFlashOs,     // esp_flash OS hooks: cache-off window per flash chunk
    SlotCount
};

enum Step : uint8_t {
    StepNone,
    // generic
    StepWait, StepRun, StepDone,
    // capture
    StepCapService, StepCapRssi, StepCapDrain, StepCapFsk, StepCapSubmit, StepCapRearm, StepCapPublish,
    StepCapSleep,
    // scheduler / profile switch
    StepProfCmd, StepProfTick, StepProfApply, StepProfPause, StepProfConfigure, StepProfWmEnter,
    StepProfWmLeave, StepProfResume, StepProfRegCheck, StepProfScan,
    // capture pause / resume internals
    StepRmtDisable, StepRmtEnable, StepRmtReceive, StepRmtDelete, StepRmtCreate,
    // decoder / pipeline
    StepDecRun, StepDecCallback, StepPipeParse, StepPipeDb, StepPipeMqtt, StepPipeEvent,
    // wM-Bus, MQTT, supervisor
    StepWmPoll, StepMqttPublish, StepLoopTick,
    // flash
    StepFlashErase, StepFlashWrite,
    // ISR
    StepIsrEnter, StepIsrExit,
    // esp_flash cache-off window (start = other core stalled, end = released)
    StepFlashOsStart, StepFlashOsEnd,
    StepCount
};

const char* slotName(uint8_t s);
const char* stepName(uint8_t s);

constexpr uint32_t kMagic = 0x4C4E4B55;   // "ULNK" (bump on every layout change)
constexpr int kCores = 2;
constexpr int kRing = 48;

struct Entry {
    uint32_t t;      // esp_timer_get_time() >> 10 (~1.024 ms units), 0 = empty
    uint32_t arg;    // step-specific (radio, profile, flash offset, pulses…)
    uint32_t tag;    // first 4 characters of the task name (events only)
    uint8_t slot, step, core, pad;
};

struct Trail {
    uint32_t magic;
    uint32_t seq;                 // events written
    Entry last[SlotCount];
    Entry byCore[kCores];
    uint32_t head[kCores];
    Entry ring[kCores][kRing];

    void reset();

    // Frequent "where am I now": slot + per-core latest only.
    inline __attribute__((always_inline)) void mark(uint8_t slot, uint8_t step, uint32_t arg, uint8_t core,
                                                    uint32_t t) {
        if (slot >= SlotCount) return;
        core &= 1;
        Entry e;
        e.t = t ? t : 1;
        e.arg = arg;
        e.tag = 0;
        e.slot = slot;
        e.step = step;
        e.core = core;
        e.pad = 0;
        last[slot] = e;
        byCore[core] = e;
    }

    // Rare event: additionally kept in the per-core history ring.
    inline __attribute__((always_inline)) void event(uint8_t slot, uint8_t step, uint32_t arg, uint8_t core,
                                                     uint32_t t, uint32_t tag) {
        if (slot >= SlotCount) return;
        core &= 1;
        mark(slot, step, arg, core, t);
        last[slot].tag = tag;
        byCore[core].tag = tag;
        const uint32_t h = head[core] % kRing;
        ring[core][h] = last[slot];
        head[core] = h + 1;
        seq++;
    }

    // JSON of a trail read back after a reset. Robust against garbage (fresh RTC RAM).
    std::string json() const;
};

// Pack up to 4 characters of a task name into a tag.
uint32_t tagOf(const char* name);

}  // namespace crumb
