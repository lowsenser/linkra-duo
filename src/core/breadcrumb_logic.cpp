#include "breadcrumb_logic.h"

#include <stdio.h>
#include <string.h>

namespace crumb {

static const char* const kSlotNames[SlotCount] = {
    "rfCapture", "rfProfiles", "rfDecoder", "rfPipe", "wmbus", "mqttPub",
    "loopTask", "flash", "isrRmt433", "isrRmt868", "isrWmbus", "flashOs",
};

static const char* const kStepNames[StepCount] = {
    "none",
    "wait", "run", "done",
    "cap.service", "cap.rssi", "cap.drain", "cap.fsk", "cap.submit", "cap.rearm", "cap.publish", "cap.sleep",
    "prof.cmd", "prof.tick", "prof.apply", "prof.pause", "prof.configure", "prof.wmEnter",
    "prof.wmLeave", "prof.resume", "prof.regCheck", "prof.scan",
    "rmt.disable", "rmt.enable", "rmt.receive", "rmt.delete", "rmt.create",
    "dec.run", "dec.callback", "pipe.parse", "pipe.db", "pipe.mqtt", "pipe.event",
    "wm.poll", "mqtt.publish", "loop.tick",
    "flash.erase", "flash.write",
    "isr.enter", "isr.exit",
    "flash.osStart", "flash.osEnd",
};

const char* slotName(uint8_t s) { return s < SlotCount ? kSlotNames[s] : "?"; }
const char* stepName(uint8_t s) { return s < StepCount ? kStepNames[s] : "?"; }

void Trail::reset() {
    memset(this, 0, sizeof(*this));
    magic = kMagic;
}

uint32_t tagOf(const char* name) {
    uint32_t v = 0;
    for (int i = 0; i < 4 && name && name[i]; i++) v |= (uint32_t)(uint8_t)name[i] << (8 * i);
    return v;
}

static uint32_t toMs(uint32_t t) { return (uint32_t)((uint64_t)t * 1024 / 1000); }

static void appendEntry(std::string& s, const Entry& e, uint32_t newest) {
    char buf[200];
    char task[5] = {0};
    for (int i = 0; i < 4; i++) {
        const char c = (char)((e.tag >> (8 * i)) & 0xFF);
        if (!c) break;
        task[i] = (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') ? c : '?';
    }
    snprintf(buf, sizeof buf,
             "{\"slot\":\"%s\",\"step\":\"%s\",\"arg\":%lu,\"core\":%u,\"t_ms\":%lu,\"age_ms\":%lu%s%s%s}",
             slotName(e.slot), stepName(e.step), (unsigned long)e.arg, (unsigned)e.core, (unsigned long)toMs(e.t),
             (unsigned long)toMs(newest - e.t), task[0] ? ",\"task\":\"" : "", task, task[0] ? "\"" : "");
    s += buf;
}

std::string Trail::json() const {
    if (magic != kMagic) return "{\"valid\":false}";
    uint32_t newest = 0;
    for (const Entry& e : last)
        if (e.t > newest) newest = e.t;
    for (const Entry& e : byCore)
        if (e.t > newest) newest = e.t;
    for (int c = 0; c < kCores; c++)
        for (const Entry& e : ring[c])
            if (e.t > newest) newest = e.t;

    std::string s = "{\"valid\":true,\"events\":" + std::to_string(seq) + ",\"uptime_ms\":" +
                    std::to_string(toMs(newest)) + ",\"cores\":[";
    bool first = true;
    for (int c = 0; c < kCores; c++) {
        if (!byCore[c].t) continue;
        if (!first) s += ",";
        first = false;
        appendEntry(s, byCore[c], newest);
    }
    s += "],\"slots\":[";
    first = true;
    for (int i = 0; i < SlotCount; i++) {
        if (!last[i].t) continue;
        if (!first) s += ",";
        first = false;
        appendEntry(s, last[i], newest);
    }
    s += "],\"history\":[";
    for (int c = 0; c < kCores; c++) {
        if (c) s += ",";
        s += "[";
        first = true;
        const uint32_t h = head[c] % kRing;
        for (int k = 0; k < kRing; k++) {   // oldest first
            const Entry& e = ring[c][(h + k) % kRing];
            if (!e.t) continue;
            if (!first) s += ",";
            first = false;
            appendEntry(s, e, newest);
        }
        s += "]";
    }
    return s + "]}";
}

}  // namespace crumb
