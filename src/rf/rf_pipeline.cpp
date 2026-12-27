#include "rf_pipeline.h"
#include "../core/breadcrumb.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>

#include "../core/event_bus.h"
#include "../integration/mqtt_bridge.h"
#include "../storage/device_database.h"
#include "rf_diag.h"
#include "rf_hunt.h"
#include "rf_logic.h"
#include "rf_profiles.h"

static constexpr int QUEUE_LEN = 32;

void SignalPipeline::begin(ResultHook hook) {
    hook_ = hook;
    queue_ = xQueueCreate(QUEUE_LEN, sizeof(Item));
    // Internal-RAM stack: it reaches SQLite (flash writes). Core 1 with the decoder.
    xTaskCreatePinnedToCore(taskFunc, "rfPipe", 12288, this, 2, nullptr, 1);
}

void SignalPipeline::submit(const char* json, const RxMeta& meta) {
    if (!queue_ || !json) return;
    // Under load keep room for real decodes: classified noise is dropped first.
    if (uxQueueMessagesWaiting(queue_) > QUEUE_LEN * 3 / 4 && strstr(json, "\"classified\"")) {
        stats.drops++;
        return;
    }
    const size_t n = strlen(json) + 1;
    Item it{(char*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM), meta};
    if (!it.json) { stats.drops++; return; }
    memcpy(it.json, json, n);
    if (xQueueSend(queue_, &it, 0) != pdTRUE) { free(it.json); stats.drops++; }
}

void SignalPipeline::taskFunc(void* arg) {
    SignalPipeline* self = (SignalPipeline*)arg;
    Item it;
    for (;;) {
        Crumb::mark(crumb::SlotPipe, crumb::StepWait);
        if (xQueueReceive(self->queue_, &it, portMAX_DELAY) != pdTRUE) continue;
        Crumb::mark(crumb::SlotPipe, crumb::StepPipeParse, it.meta.profile);
        self->process(it.json, it.meta);
        free(it.json);
    }
}

void SignalPipeline::process(char* message, const RxMeta& meta) {
    JsonDocument doc;
    if (deserializeJson(doc, message)) {
        Serial.println("[RF] JSON parse error");
        return;
    }
    const bool is868 = meta.radio == 1;
    const int pidx = meta.profile;
    const bool havePidx = pidx >= 0 && pidx < RX_PROFILE_COUNT;

    // Plausibility: a decoder with a short checksum (CRC8) occasionally accepts a
    // noise burst; such phantoms report impossible values (160 °C, 205 %, 4100 hPa).
    if (const char* bad = rflogic::implausibleField(doc.as<JsonObjectConst>())) {
        stats.implausible++;
        snprintf(stats.implausibleLast, sizeof(stats.implausibleLast), "%s (%s)", (const char*)(doc["model"] | "?"), bad);
        Serial.printf("[RF] Unplausibel verworfen: %s\n", stats.implausibleLast);
        return;
    }

    // Nexus sensor whose telegram was read as Bresser or Rubicson: keep one device.
    static rflogic::TwinMerger twins;
    if ((!rflogic::TwinMerger::isTwinModel(doc["model"] | "") ||
         DeviceDatabase::getInstance().isDevicePersisted(rflogic::deviceKey("Nexus-TH", doc["id"]).c_str())) &&
        twins.merge(doc.as<JsonObject>(), meta.rxMs ? meta.rxMs : millis()))
        Serial.println("[RF] Telegramm als Nexus-TH geführt (gleicher Sensor)");

    RFSignal signal;
    signal.timestamp = millis();
    signal.frequency = havePidx ? RX_PROFILES[pidx].freqMHz : meta.freqHz / 1e6f;
    signal.rssi = doc["rssi"] | (int)meta.rssi;
    signal.protocol = doc["model"] | "unknown";
    signal.data = message;
    signal.model = doc["model"] | "";
    signal.id = doc["id"] | -1;
    signal.temperature = doc["temperature_C"] | NAN;
    signal.humidity = doc["humidity"] | NAN;
    signal.battery_ok = doc["battery_ok"] | -1;
    signal.channel = doc["channel"] | -1;

    const bool isUndecoded = signal.model.startsWith("undecoded") || signal.protocol.startsWith("undecoded");
    bool isClassified = doc["status"].is<const char*>() && strcmp(doc["status"] | "", "classified") == 0;
    const bool isWmbus = signal.model.startsWith("wMBus");
    const uint32_t rxMs = meta.rxMs ? meta.rxMs : millis();   // wM-Bus frames carry no time

    // Copies of one sensor transmission: the first one is enough. Buttons and remotes are
    // passed on as before (a second press may carry the same data).
    if (!isUndecoded && !isClassified && !isWmbus && rflogic::isSensor(doc.as<JsonObjectConst>())) {
        static rflogic::RepeatFilter<64> seen;
        if (seen.isRepeat(rflogic::payloadHash(doc.as<JsonObjectConst>()), rxMs)) {
            stats.repeats++;
            return;
        }
    }

    // Confirmation: a NEW device is accepted only after its second transmission within
    // 15 min. Noise phantoms (decoders without/with a short checksum) appear once with
    // a random id; real sensors repeat every 30-60 s and remotes resend on the next
    // press. Known devices pass at once. wM-Bus telegrams carry CRC16 per block.
    if (!isUndecoded && !isClassified && signal.model.length() > 0 && !isWmbus) {
        const std::string key = rflogic::deviceKey(signal.model.c_str(), doc["id"]);
        static rflogic::ConfirmGate<256> pending;   // first sightings (2 KB)
        const bool ok = DeviceDatabase::getInstance().isDevicePersisted(key.c_str()) ||
                        pending.admit(rflogic::keyHash(key), rxMs);
        if (!ok) {
            stats.unconfirmed++;
            Serial.printf("[RF] %s unbestätigt: %s (RSSI %d) noise %d train %lu\n", is868 ? "868" : "433", key.c_str(),
                          signal.rssi, (int)meta.noise, (unsigned long)meta.train);
            isClassified = true;   // published as raw, not stored
            doc["unconfirmed"] = true;
        }
    }

    const bool decoded = !isClassified && !isUndecoded;
    if (decoded) stats.decoded[is868 ? 1 : 0]++;
    else stats.classified[is868 ? 1 : 0]++;
    if (hook_ && havePidx) hook_(pidx, decoded, signal.timestamp);

    const uint32_t freeHeap = ESP.getFreeHeap();
    if (decoded && signal.model.length() > 0) {
        // Known devices are rewritten at most every 15 min: every SQLite write erases
        // LittleFS sectors, and a flash erase stalls both cores. wM-Bus meters (100+
        // neighbours) are not auto-saved.
        const std::string deviceKey = rflogic::deviceKey(signal.model.c_str(), doc["id"]);
        const bool known = DeviceDatabase::getInstance().isDevicePersisted(deviceKey.c_str());
        static rflogic::WriteThrottle<192> lastWrite;
        const bool write = (known || !isWmbus) && lastWrite.due(rflogic::keyHash(deviceKey), millis(), known);
        if (write) {
            Crumb::event(crumb::SlotPipe, crumb::StepPipeDb, pidx);
            DeviceDatabase::getInstance().insertOrUpdate(deviceKey.c_str(), signal.model.c_str(), signal.id,
                                                         signal.channel, signal.temperature, signal.humidity,
                                                         signal.battery_ok, signal.rssi, signal.frequency, "{}");
        }
        // MQTT gets every reading of a released device; publishReading only enqueues.
        Crumb::mark(crumb::SlotPipe, crumb::StepPipeMqtt, pidx);
        if (DeviceDatabase::getInstance().isMqttEnabled(deviceKey.c_str()))
            MqttBridge::getInstance().publishReading(deviceKey.c_str(), signal);
    }

    const char* band = is868 ? "868" : "433";
    Crumb::mark(crumb::SlotPipe, crumb::StepPipeEvent, pidx);
    if (!decoded) {
        // Classified/unconfirmed: lightweight publish (no enrichment)
        if (freeHeap > 24000) {
            doc["band"] = band;
            if (havePidx) {
                doc["rx_profile"] = RX_PROFILES[pidx].id;
                doc["modulation"] = RX_PROFILES[pidx].mod == RxMod::OOK ? "OOK" : "FSK";
            }
            doc["frequency"] = signal.frequency;
            doc["rssi"] = signal.rssi;
            doc["decoded"] = false;
            doc["classified"] = true;
            String out;
            serializeJson(doc, out);
            EventBus::getInstance().publish(SystemEvent::RF_SIGNAL_RECEIVED, out);
        }
        return;
    }

    if (freeHeap < 20000) {
        static uint32_t lastWarn = 0;
        if (millis() - lastWarn > 5000) {
            Serial.printf("[RF] Heap kritisch (%u Bytes) – Live-Ereignis ausgelassen\n", freeHeap);
            lastWarn = millis();
        }
    } else {
        // Enrich the rtl_433 JSON with what the web UI needs
        doc["frequency"] = signal.frequency;
        doc["protocol"] = signal.protocol;
        doc["decoded"] = true;
        if (havePidx) {
            doc["rx_profile"] = RX_PROFILES[pidx].id;
            doc["modulation"] = RX_PROFILES[pidx].mod == RxMod::OOK ? "OOK" : RX_PROFILES[pidx].mod == RxMod::WMBUS ? "wM-Bus" : "FSK";
        }
        if (!isWmbus) doc["capture"] = "rmt";
        const int noise = meta.noise;
        if (noise < -20) {
            doc["noise_dBm"] = noise;
            doc["snr_dB"] = signal.rssi - noise;
        }
        if (meta.freqEst != 0x7FFF && !isWmbus) doc["freq_offset_kHz"] = serialized(String(meta.freqEst * 1.587f, 1));
        if (meta.belowLevel) doc["below_threshold"] = true;
        RfHunt::get().record(doc, is868, havePidx ? RX_PROFILES[pidx].id : nullptr, signal.rssi,
                             noise < -20 ? signal.rssi - noise : -99);
        doc["band"] = band;
        if (DeviceDatabase::getInstance().isDevicePersisted(rflogic::deviceKey(signal.model.c_str(), doc["id"]).c_str()))
            doc["persisted"] = true;
        String out;
        serializeJson(doc, out);
        EventBus::getInstance().publish(SystemEvent::RF_SIGNAL_RECEIVED, out);
    }
    if (is868) rfTrace868('D', 0, 0, signal.rssi, 0, 0, signal.model.c_str());
    Serial.printf("[RF] %s decoded: %s (RSSI %d, profile %s) noise %d train %lu", band, signal.model.c_str(), signal.rssi,
                  havePidx ? RX_PROFILES[pidx].id : "?", (int)meta.noise, (unsigned long)meta.train);
    if (!isWmbus && !isnan(signal.temperature)) Serial.printf(" ch %d %.1f C %.0f %%", signal.channel, signal.temperature, signal.humidity);
    Serial.println();
}
