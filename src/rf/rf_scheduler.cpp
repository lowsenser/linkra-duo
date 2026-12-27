#include "rf_scheduler.h"

#include "../core/breadcrumb.h"
#include "rf_diag.h"
#include "rf_hunt.h"

static int profileIndex(const char* id) {
    for (int i = 0; i < RX_PROFILE_COUNT; i++)
        if (strcmp(RX_PROFILES[i].id, id) == 0) return i;
    return -1;
}

void ProfileScheduler::begin(Cc1101Radio* radios, PulseCapture* caps, WmbusRadio* wmbus, ScanEngine* scan, IqSpectrum* spectrum) {
    radios_ = radios;
    caps_ = caps;
    wmbus_ = wmbus;
    scan_ = scan;
    spectrum_ = spectrum;
    cmdQ_ = xQueueCreate(4, sizeof(Cmd));
    applyHome();   // both radios start in their home profile
    // Priority 3: above the decoder (2) on core 1, which otherwise starved the
    // rotation for minutes under noise load.
    xTaskCreatePinnedToCore(taskFunc, "rfProfiles", 4096, this, 3, &task_, 1);
}

RxProfile ProfileScheduler::effective(int idx) const {
    RxProfile p = RX_PROFILES[idx];
    const bool slot433 = strcmp(p.id, "tune433") == 0, slot868 = strcmp(p.id, "tune868") == 0;
    if ((slot433 && tuneSet_[0]) || (slot868 && tuneSet_[1])) {
        const RxProfile& t = tuneParams_[slot868 ? 1 : 0];
        p.mod = t.mod; p.freqMHz = t.freqMHz; p.bitrateKbps = t.bitrateKbps; p.devKHz = t.devKHz;
        p.bwKHz = t.bwKHz; p.agc2 = t.agc2; p.agc1 = t.agc1; p.agc0 = t.agc0; p.frend1 = t.frend1;
        p.fsctrl1 = t.fsctrl1;
        if (t.minPulseUs) p.minPulseUs = t.minPulseUs;
        p.levelGate = t.levelGate; p.idleUs = t.idleUs; p.foldHighUs = t.foldHighUs;
    }
    return p;
}

bool ProfileScheduler::send(const Cmd& c) {
    if (!cmdQ_ || xQueueSend(cmdQ_, &c, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    if (task_) xTaskNotifyGive(task_);
    return true;
}

bool ProfileScheduler::pinProfile(const char* id, uint32_t durationMs) {
    const int idx = profileIndex(id);
    if (idx < 0) return false;
    Cmd c = {};
    c.type = CmdType::Pin; c.profile = idx; c.ms = durationMs;
    return send(c);
}

bool ProfileScheduler::setTune(const RxProfile& params, uint32_t durationMs) {
    const int idx = profileIndex(params.is868 ? "tune868" : "tune433");
    if (idx < 0) return false;
    Cmd c = {};
    c.type = CmdType::Tune; c.profile = idx; c.ms = durationMs; c.tune = params;
    return send(c);
}

void ProfileScheduler::setRotation(bool enabled) {
    rotation_ = enabled;   // visible at once in the status JSON
    Cmd c = {};
    c.type = CmdType::Rotation; c.flag = enabled;
    send(c);
}

void ProfileScheduler::setScanMode(ScanMode mode, const SweepConfig& cfg) {
    Cmd c = {};
    c.type = mode == ScanMode::CONTINUOUS_SWEEP ? CmdType::Sweep : CmdType::Fixed;
    c.a = cfg;
    send(c);
}

void ProfileScheduler::startDualScan(const SweepConfig& cfg433, const SweepConfig& cfg868) {
    Cmd c = {};
    c.type = CmdType::DualScan; c.a = cfg433; c.b = cfg868;
    send(c);
}

void ProfileScheduler::noteResult(int profile, bool decoded, uint32_t nowMs) {
    if (profile < 0 || profile >= RX_PROFILE_COUNT) return;
    if (decoded) { stats_[profile].decodes++; stats_[profile].lastDecodeMs = nowMs; }
    else stats_[profile].unparsed++;
    if (decoded && scan_->mode() == ScanMode::DUAL_SCAN) scan_->noteDecoded(RX_PROFILES[profile].is868);
}

void ProfileScheduler::noteUnparsed(int profile) {
    if (profile >= 0 && profile < RX_PROFILE_COUNT) stats_[profile].unparsed++;
}

// Pause the capture, reconfigure the radio (async or wM-Bus packet mode), resume.
void ProfileScheduler::apply(int idx) {
    if (idx < 0 || idx >= RX_PROFILE_COUNT) return;
    const RxProfile p = effective(idx);
    const int m = p.is868 ? 1 : 0;
    Cc1101Radio& radio = radios_[m];
    if (!radio.ok() || spectrum_->owned() == m) return;   // module missing or lent to the spectrum: never touch it
    PulseCapture& cap = caps_[m];
    Crumb::event(crumb::SlotProfiles, crumb::StepProfApply, idx);
    Crumb::mark(crumb::SlotProfiles, crumb::StepProfPause, m);
    cap.pause();
    {
        Cc1101Radio::Lock l(radio);
        if (m == 1 && wmbus_->active() && p.mod != RxMod::WMBUS) {
            Crumb::event(crumb::SlotProfiles, crumb::StepProfWmLeave, idx);
            wmbus_->leave();
        }
        if (p.mod == RxMod::WMBUS) {
            Crumb::event(crumb::SlotProfiles, crumb::StepProfWmEnter, idx);
            wmbus_->enter(p, idx);
            cap.packetMode = true;
        } else {
            Crumb::mark(crumb::SlotProfiles, crumb::StepProfConfigure, idx);
            if (radio.configureAsync(p) != RADIOLIB_ERR_NONE) radio.configureAsync(p);   // one retry; errors are logged
        }
    }
    const uint32_t now = millis();
    if (active_[m] >= 0) stats_[active_[m]].activeMs += now - startMs_[m];
    active_[m] = idx;
    startMs_[m] = now;
    lastRegCheck_[m] = now;
    stats_[idx].visits++;
    if (m == 1) rfTrace868('P', 0, 0, 0, 0, 0, p.id);
    if (p.mod == RxMod::WMBUS) return;   // capture stays paused, GDO0 is the FIFO interrupt
    RxMeta meta;
    meta.radio = m;
    meta.profile = idx;
    meta.fsk = p.mod == RxMod::FSK;
    meta.freqHz = p.freqMHz * 1e6f;
    Crumb::mark(crumb::SlotProfiles, crumb::StepProfResume, idx);
    cap.resume(capture::paramsFor(p), meta);
    Crumb::event(crumb::SlotProfiles, crumb::StepDone, idx);
}

void ProfileScheduler::applyHome() {
    apply(rot_.home(false));
    apply(rot_.home(true));
}

// Lend a module to the spectrum and take it back. The request itself is kept in
// IqSpectrum, so fast retuning and a change of the module need no extra commands.
void ProfileScheduler::spectrumStep() {
    int m = spectrum_->owned();
    if (m >= 0 && spectrum_->finished()) {
        spectrum_->release();
        startMs_[m] = millis();   // the time on loan does not count for the profile
        apply(rot_.home(m == 1));
        Serial.printf("[RF] Spektrum %s beendet, normaler Empfang\n", m ? "868" : "433");
    }
    uint32_t gen;
    m = spectrum_->wanted(&gen);
    if (m < 0 || spectrum_->owned() >= 0) return;
    if (!radios_[m].ok()) { spectrum_->fail(gen, "Funkmodul nicht vorhanden"); return; }
    if (scan_->mode() != ScanMode::FIXED) { spectrum_->fail(gen, "Suchlauf läuft"); return; }
    caps_[m].pause();
    if (m == 1 && wmbus_->active()) wmbus_->leave();
    caps_[m].packetMode = false;
    if (active_[m] >= 0) stats_[active_[m]].activeMs += millis() - startMs_[m];
    startMs_[m] = millis();
    if (spectrum_->start(m, gen, radios_[m])) Serial.printf("[RF] Spektrum %s gestartet\n", m ? "868" : "433");
    else apply(rot_.home(m == 1));
}

void ProfileScheduler::handle(const Cmd& c) {
    // a sweep needs both modules; the web server refuses it while the spectrum runs
    if ((c.type == CmdType::Sweep || c.type == CmdType::DualScan) && (spectrum_->owned() >= 0 || spectrum_->wanted() >= 0)) return;
    switch (c.type) {
    case CmdType::Pin:
        if (scan_->mode() != ScanMode::FIXED) return;
        pinnedUntil_ = millis() + c.ms;
        pinned_ = c.profile;
        break;
    case CmdType::Tune: {
        const int slot = c.tune.is868 ? 1 : 0;
        tuneParams_[slot] = c.tune;
        tuneSet_[slot] = true;
        pinnedUntil_ = millis() + c.ms;
        pinned_ = c.profile;
        if (active_[slot] == c.profile) apply(c.profile);   // re-apply new values at once
        break;
    }
    case CmdType::Rotation:
        rotation_ = c.flag;
        if (!c.flag) { pinned_ = -1; applyHome(); }
        break;
    case CmdType::Fixed:
        scan_->stop();
        applyHome();
        break;
    case CmdType::Sweep:
        scan_->stop();
        pinned_ = -1;
        applyHome();
        scan_->startSweep(c.a);
        break;
    case CmdType::DualScan:
        scan_->stop();
        pinned_ = -1;
        applyHome();
        scan_->startDual(c.a, c.b);
        break;
    }
}

void ProfileScheduler::tick(uint32_t now) {
    int pinned = pinned_;
    if (pinned >= 0 && (int32_t)(now - pinnedUntil_) >= 0) pinned_ = pinned = -1;
    for (int m = 0; m < 2; m++) {
        if (!radios_[m].ok() || spectrum_->owned() == m) continue;
        const bool is868 = m == 1;
        const int cur = active_[m];
        const int hunt = is868 && pinned < 0 ? RfHunt::get().profile868(now) : -1;   // weather-station hunt
        if (cur >= 0) RfHunt::get().noteDwell(cur, 200);
        const bool busy = caps_[m].receiving();
        const auto d = rot_.decide(is868, cur, now, startMs_[m], pinned, hunt, rotation_, busy);
        if (d.hold) continue;   // don't cut a telegram in half (max 3 s grace)
        const int next = d.next;
        if (next == cur && cur >= 0 && now - lastRegCheck_[m] > 2000 && !(is868 && wmbus_->active())) {
            lastRegCheck_[m] = now;
            Crumb::mark(crumb::SlotProfiles, crumb::StepProfRegCheck, m);
            if (!radios_[m].checkRegs()) {
                Serial.printf("[RF] %s: CC1101-Register fremd verändert (%s) – Profil neu geschrieben\n",
                              is868 ? "868" : "433", radios_[m].regErrorLast);
                apply(cur);
                continue;   // startMs_ is newer than now
            }
        }
        if (next != cur) apply(next);
        else if (cur >= 0 && now - startMs_[m] >= rot_.dwell(cur)) {   // single-profile module
            stats_[cur].activeMs += now - startMs_[m];
            startMs_[m] = now;
        }
    }
}

void ProfileScheduler::taskFunc(void* arg) {
    ProfileScheduler* self = (ProfileScheduler*)arg;
    vTaskDelay(pdMS_TO_TICKS(5000));   // let the noise floors settle in the home profiles
    for (;;) {
        const bool scanning = self->scan_->mode() != ScanMode::FIXED;
        Crumb::mark(crumb::SlotProfiles, crumb::StepWait);
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(scanning ? 10 : 200));
        Cmd c;
        while (xQueueReceive(self->cmdQ_, &c, 0) == pdTRUE) {
            Crumb::event(crumb::SlotProfiles, crumb::StepProfCmd, (uint32_t)c.type);
            self->handle(c);
        }
        self->spectrumStep();
        const uint32_t now = millis();
        if (self->scan_->mode() != ScanMode::FIXED) {
            Crumb::mark(crumb::SlotProfiles, crumb::StepProfScan);
            if (!self->scan_->step(now)) {
                Serial.println("[RF] Suchlauf beendet – Heimprofile");
                self->applyHome();
            }
            continue;
        }
        Crumb::mark(crumb::SlotProfiles, crumb::StepProfTick);
        self->tick(now);
    }
}
