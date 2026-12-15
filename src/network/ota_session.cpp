#include "ota_session.h"

#include <ArduinoJson.h>
#include <Update.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>

#include "update_check.h"

namespace OtaSession {

namespace {
SemaphoreHandle_t mtx = nullptr;
bool on = false;
const esp_partition_t* part = nullptr;
esp_ota_handle_t handle = 0;
uint32_t total = 0, done = 0;
uint8_t expected[32];
bool haveExpected = false;
char expectedHex[65] = "";
mbedtls_sha256_context sha;
uint8_t* buf = nullptr;          // one chunk, PSRAM
size_t chunkLen = 0, chunkGot = 0;
uint32_t chunkOffset = 0;
bool chunkOpen = false, chunkSkip = false;
uint32_t lastActivityMs = 0;

struct Guard {
    Guard() {
        if (!mtx) mtx = xSemaphoreCreateMutex();
        xSemaphoreTake(mtx, portMAX_DELAY);
    }
    ~Guard() { xSemaphoreGive(mtx); }
};

bool parseHex(const char* s, uint8_t out[32]) {
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

void resetLocked() {
    if (on && handle) esp_ota_abort(handle);
    if (on) mbedtls_sha256_free(&sha);
    if (buf) heap_caps_free(buf);
    buf = nullptr;
    on = false;
    handle = 0;
    part = nullptr;
    total = done = 0;
    chunkOpen = false;
}

void expireLocked() {
    if (on && millis() - lastActivityMs > kIdleTimeoutMs) {
        Serial.println("[OTA] Sitzung ohne Aktivität – abgebrochen");
        resetLocked();
    }
}

// Flash writes must not read from PSRAM (the cache is off while flash is written):
// copy through an internal-RAM buffer.
bool writeFlash(const uint8_t* data, size_t len) {
    static uint8_t bounce[4096];
    for (size_t o = 0; o < len; o += sizeof bounce) {
        const size_t n = len - o < sizeof bounce ? len - o : sizeof bounce;
        memcpy(bounce, data + o, n);
        if (esp_ota_write(handle, bounce, n) != ESP_OK) return false;
    }
    return true;
}
}  // namespace

bool active() {
    Guard g;
    expireLocked();
    return on;
}

uint32_t offset() { Guard g; return done; }
uint32_t size() { Guard g; return total; }

int begin(uint32_t size, const char* sha256Hex, String& err) {
    Guard g;
    expireLocked();
    uint8_t want[32];
    const bool haveWant = parseHex(sha256Hex, want);
    if (on) {
        // same image again: resume instead of starting over
        if (size == total && haveWant == haveExpected && (!haveWant || memcmp(want, expected, 32) == 0)) {
            lastActivityMs = millis();
            Serial.printf("[OTA] Sitzung fortgesetzt bei %lu von %lu Bytes\n", (unsigned long)done, (unsigned long)total);
            return 0;
        }
        err = "Es läuft bereits ein anderes Update";
        return 409;
    }
    if (Update.isRunning() || UpdateCheck::get().busy()) { err = "Es läuft bereits ein Update"; return 409; }
    // A freshly installed image runs "on probation" until the Supervisor confirms it
    // (90 s with WiFi); ESP-IDF refuses a new update until then (rollback target).
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        err = "Die laufende Firmware ist noch in der Prüfphase (bis 90 s nach dem Start) – gleich erneut versuchen";
        return 503;
    }
    part = esp_ota_get_next_update_partition(nullptr);
    if (!part) { err = "Kein OTA-Slot vorhanden"; return 500; }
    if (size < 1024 || size > part->size) { err = "Größe passt nicht in den OTA-Slot"; return 400; }
    buf = (uint8_t*)heap_caps_malloc(kChunkMax, MALLOC_CAP_SPIRAM);
    if (!buf) { err = "Kein Speicher"; part = nullptr; return 500; }
    const esp_err_t be = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (be != ESP_OK) {
        heap_caps_free(buf);
        buf = nullptr;
        part = nullptr;
        err = String("OTA-Start fehlgeschlagen (") + esp_err_to_name(be) + ")";
        Serial.printf("[OTA] %s\n", err.c_str());
        return 500;
    }
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    total = size;
    done = 0;
    haveExpected = haveWant;
    if (haveWant) { memcpy(expected, want, 32); strlcpy(expectedHex, sha256Hex, sizeof expectedHex); }
    on = true;
    chunkOpen = false;
    lastActivityMs = millis();
    Serial.printf("[OTA] Sitzung: %lu Bytes nach %s%s\n", (unsigned long)size, part->label,
                  haveWant ? " (mit SHA-256)" : "");
    return 0;
}

int startChunk(uint32_t off, size_t len, String& err) {
    Guard g;
    expireLocked();
    if (!on) { err = "Keine Update-Sitzung"; return 409; }
    if (len == 0 || len > kChunkMax) { err = "Ungültige Stückgröße"; return 400; }
    lastActivityMs = millis();
    chunkOpen = true;
    chunkOffset = off;
    chunkLen = len;
    chunkGot = 0;
    // already written (the acknowledgement got lost): accept, do not write again
    chunkSkip = off + len <= done;
    if (!chunkSkip && off != done) { chunkOpen = false; err = "Falscher Offset"; return 409; }
    if (!chunkSkip && off + len > total) { chunkOpen = false; err = "Über das Image-Ende hinaus"; return 400; }
    return 0;
}

void addData(const uint8_t* data, size_t len) {
    Guard g;
    if (!chunkOpen || chunkSkip) return;
    if (chunkGot + len > chunkLen) len = chunkLen - chunkGot;
    memcpy(buf + chunkGot, data, len);
    chunkGot += len;
}

int endChunk(String& err) {
    Guard g;
    if (!chunkOpen) { err = "Kein Stück offen"; return 409; }
    chunkOpen = false;
    lastActivityMs = millis();
    if (chunkSkip) return 0;
    if (chunkGot != chunkLen) { err = "Stück unvollständig"; return 400; }
    if (chunkOffset == 0 && buf[0] != 0xE9) { err = "Kein ESP32-Firmware-Image"; resetLocked(); return 400; }
    if (!writeFlash(buf, chunkLen)) { err = "Flash-Schreibfehler"; resetLocked(); return 500; }
    mbedtls_sha256_update(&sha, buf, chunkLen);
    done += chunkLen;
    return 0;
}

int finish(String& err) {
    Guard g;
    expireLocked();
    if (!on) { err = "Keine Update-Sitzung"; return 409; }
    if (done != total) { err = "Image unvollständig"; return 409; }
    uint8_t got[32];
    mbedtls_sha256_finish(&sha, got);
    mbedtls_sha256_free(&sha);
    if (haveExpected && memcmp(got, expected, 32) != 0) {
        esp_ota_abort(handle);
        handle = 0;
        on = false;
        resetLocked();
        err = "Prüfsumme stimmt nicht – Update verworfen";
        return 400;
    }
    const esp_err_t e = esp_ota_end(handle);   // validates the image (header, appended hash)
    handle = 0;
    if (e != ESP_OK) { on = false; resetLocked(); err = "Image ungültig"; return 400; }
    if (esp_ota_set_boot_partition(part) != ESP_OK) { on = false; resetLocked(); err = "Boot-Slot nicht umschaltbar"; return 500; }
    Serial.printf("[OTA] %lu Bytes in %s geschrieben, Prüfsumme ok – Neustart\n", (unsigned long)total, part->label);
    on = false;   // sha already freed
    if (buf) heap_caps_free(buf);
    buf = nullptr;
    return 0;
}

void abort(const char* why) {
    Guard g;
    if (on) Serial.printf("[OTA] Sitzung abgebrochen (%s)\n", why);
    resetLocked();
}

String statusJson() {
    Guard g;
    expireLocked();
    JsonDocument d;
    d["active"] = on;
    d["offset"] = done;
    d["size"] = total;
    d["chunkMax"] = kChunkMax;
    if (on && part) d["partition"] = part->label;
    if (on && haveExpected) d["sha256"] = expectedHex;
    String out;
    serializeJson(d, out);
    return out;
}

}  // namespace OtaSession
