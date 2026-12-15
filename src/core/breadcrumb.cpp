#include "breadcrumb.h"

#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/task.h>

RTC_NOINIT_ATTR crumb::Trail g_crumbTrail;
bool g_crumbLive = false;   // DRAM: false on every boot until install()

namespace {
crumb::Trail* s_prev = nullptr;   // copy of the previous boot's trail (PSRAM)
int s_prevReason = -1;

// esp_flash OS hooks: every flash chunk runs between start() (cache off, other core
// stalled with interrupts masked) and end(). Both marks are written while the cache
// is still/again on, so nothing here runs from flash with the cache disabled.
// osStart without a matching osEnd = the lockup happened inside a cache-off window.
esp_flash_os_functions_t s_osFuncs;              // DRAM copy with our start/end
const esp_flash_os_functions_t* s_osOrig = nullptr;
DRAM_ATTR uint32_t s_osSeq = 0;

IRAM_ATTR esp_err_t osStart(void* arg, uint32_t flags) {
    Crumb::mark(crumb::SlotFlashOs, crumb::StepFlashOsStart, ++s_osSeq);
    return s_osOrig->start(arg, flags);
}
IRAM_ATTR esp_err_t osEnd(void* arg) {
    const esp_err_t r = s_osOrig->end(arg);
    Crumb::mark(crumb::SlotFlashOs, crumb::StepFlashOsEnd, s_osSeq);
    return r;
}

void hookFlashOs() {
    esp_flash_t* chip = esp_flash_default_chip;
    if (!chip || !chip->os_func || !chip->os_func->start || !chip->os_func->end) return;
    s_osOrig = chip->os_func;
    s_osFuncs = *s_osOrig;
    s_osFuncs.start = osStart;
    s_osFuncs.end = osEnd;
    chip->os_func = &s_osFuncs;
}
}

namespace Crumb {
void install() {
    s_prevReason = (int)esp_reset_reason();
    if (g_crumbTrail.magic == crumb::kMagic) {
        s_prev = (crumb::Trail*)heap_caps_malloc(sizeof(crumb::Trail), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_prev) memcpy(s_prev, &g_crumbTrail, sizeof(crumb::Trail));
    }
    g_crumbTrail.reset();
    g_crumbLive = true;
    hookFlashOs();
    Serial.printf("[Crash] Wegpunktschreiber aktiv (%u Bytes RTC), Flash-Haken %s, vorheriger Lauf %s\n",
                  (unsigned)sizeof(crumb::Trail), s_osOrig ? "an" : "aus", s_prev ? "gesichert" : "ohne Spur");
}

String json() {
    String s = "{\"reset_reason\":" + String(s_prevReason) + ",\"trail\":";
    s += s_prev ? s_prev->json().c_str() : "{\"valid\":false}";
    return s + "}";
}

void event(crumb::Slot slot, crumb::Step step, uint32_t arg) {
    if (!g_crumbLive) return;
    const uint32_t tag = crumb::tagOf(pcTaskGetName(nullptr));
    const uint32_t s = portSET_INTERRUPT_MASK_FROM_ISR();
    g_crumbTrail.event(slot, step, arg, (uint8_t)xPortGetCoreID(), now(), tag);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
}
}  // namespace Crumb

// Hook of the rtl_433 decoder library (no include path to src/ from lib/).
extern "C" void linkraCrumb(uint8_t slot, uint8_t step, uint32_t arg) {
    Crumb::mark((crumb::Slot)slot, (crumb::Step)step, arg);
}

// ---- flash writes (linker wraps, see platformio.ini) -------------------------
// Every LittleFS/SQLite, NVS and OTA write ends here. A flash erase stalls both
// cores with the cache off; if the lockup happens there, the trail shows it.
// Erases go into the history (with task name); page writes only update the slot.
extern "C" {
esp_err_t __real_esp_partition_erase_range(const esp_partition_t* p, size_t off, size_t size);
esp_err_t __real_esp_partition_write(const esp_partition_t* p, size_t off, const void* src, size_t size);
esp_err_t __real_esp_partition_write_raw(const esp_partition_t* p, size_t off, const void* src, size_t size);

esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t* p, size_t off, size_t size) {
    Crumb::event(crumb::SlotFlash, crumb::StepFlashErase, (p ? p->address : 0) + off);
    const esp_err_t r = __real_esp_partition_erase_range(p, off, size);
    Crumb::mark(crumb::SlotFlash, crumb::StepDone, (uint32_t)size);
    return r;
}
esp_err_t __wrap_esp_partition_write(const esp_partition_t* p, size_t off, const void* src, size_t size) {
    Crumb::mark(crumb::SlotFlash, crumb::StepFlashWrite, (p ? p->address : 0) + off);   // many per write: no history
    const esp_err_t r = __real_esp_partition_write(p, off, src, size);
    Crumb::mark(crumb::SlotFlash, crumb::StepDone, (uint32_t)size);
    return r;
}
esp_err_t __wrap_esp_partition_write_raw(const esp_partition_t* p, size_t off, const void* src, size_t size) {
    Crumb::mark(crumb::SlotFlash, crumb::StepFlashWrite, (p ? p->address : 0) + off);   // many per write: no history
    const esp_err_t r = __real_esp_partition_write_raw(p, off, src, size);
    Crumb::mark(crumb::SlotFlash, crumb::StepDone, (uint32_t)size);
    return r;
}
}
