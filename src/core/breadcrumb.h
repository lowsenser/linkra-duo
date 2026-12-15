#pragma once
// Device side of the breadcrumb trail (see breadcrumb_logic.h). The trail sits in
// RTC memory and survives the hard reset of the interrupt watchdog, where neither
// the panic handler nor the core dump run. After the reset, /api/diag/crash shows
// what every task and ISR did last.
//
// Crumb::mark()/event() are inline, IRAM-safe (no flash code, no PSRAM) and may be
// called from ISRs. Flash erase/write is recorded centrally via linker wraps of
// esp_partition_erase_range/write/write_raw (platformio.ini).
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>

#include "breadcrumb_logic.h"

extern crumb::Trail g_crumbTrail;
extern bool g_crumbLive;

namespace Crumb {
void install();       // early in setup(): keeps the previous boot's trail, starts a new one
String json();        // trail of the previous boot (before the last reset)

inline __attribute__((always_inline)) uint32_t now() { return (uint32_t)(esp_timer_get_time() >> 10); }

inline __attribute__((always_inline)) void mark(crumb::Slot slot, crumb::Step step, uint32_t arg = 0) {
    if (!g_crumbLive) return;
    const uint32_t s = portSET_INTERRUPT_MASK_FROM_ISR();
    g_crumbTrail.mark(slot, step, arg, (uint8_t)xPortGetCoreID(), now());
    portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
}

// Tasks only (reads the task name).
void event(crumb::Slot slot, crumb::Step step, uint32_t arg = 0);
}  // namespace Crumb
