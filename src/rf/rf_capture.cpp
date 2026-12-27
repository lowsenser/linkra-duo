#include "rf_capture.h"

#include <esp_heap_caps.h>
#include <esp_timer.h>

#include "../core/breadcrumb.h"
#include "../core/event_bus.h"
#include "rf_diag.h"

static inline bool after(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }   // a later than b

static TaskHandle_t s_task = nullptr;   // capture task, woken by the ISR to re-arm

bool PulseCapture::begin(Cc1101Radio& radio, uint32_t memBlockSymbols) {
    radio_ = &radio;
    memSymbols_ = memBlockSymbols;
    mtx_ = xSemaphoreCreateMutex();
    const uint32_t ps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const uint32_t in = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;   // ISR-written: must stay reachable with cache off
    sym_ = (rmt_symbol_word_t*)heap_caps_malloc(SYM_N * sizeof(rmt_symbol_word_t), in);
    anc_ = (Anchor*)heap_caps_calloc(ANC_N, sizeof(Anchor), in);
    seg_ = (Seg*)heap_caps_calloc(SEG_N, sizeof(Seg), ps);
    rh_ = (RssiSample*)heap_caps_calloc(RSSI_N, sizeof(RssiSample), ps);
    lv_ = (uint8_t*)heap_caps_malloc(SEG_N, ps);
    du_ = (uint32_t*)heap_caps_malloc(SEG_N * sizeof(uint32_t), ps);
    chunk_ = (rmt_symbol_word_t*)heap_caps_malloc(CHUNK_SYM * sizeof(rmt_symbol_word_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!mtx_ || !sym_ || !anc_ || !seg_ || !rh_ || !lv_ || !du_ || !chunk_) {
        Serial.printf("[RF] Erfassung %s: kein Speicher\n", radio.name());
        return false;
    }
    setSensitivity(level_);
    if (!createChannel()) return false;
    Serial.printf("[RF] Erfassung %s: RMT auf GPIO %d (%lu Symbole Hardwarepuffer)\n", radio.name(), radio.gdo0(),
                  (unsigned long)memSymbols_);
    return true;
}

bool PulseCapture::createChannel() {
    rmt_rx_channel_config_t cc = {};
    cc.gpio_num = (gpio_num_t)radio_->gdo0();
    cc.clk_src = RMT_CLK_SRC_DEFAULT;
    cc.resolution_hz = 1000000;                  // 1 tick = 1 us
    cc.mem_block_symbols = memSymbols_;
    if (rmt_new_rx_channel(&cc, &chan_) != ESP_OK) {
        Serial.printf("[RF] Erfassung %s: RMT-Kanal nicht verfügbar\n", radio_->name());
        chan_ = nullptr;
        return false;
    }
    rmt_rx_event_callbacks_t cbs = {};
    cbs.on_recv_done = onRecv;
    rmt_rx_register_event_callbacks(chan_, &cbs, this);
    return true;
}

void PulseCapture::deleteChannel() {
    if (!chan_) return;
    rmt_disable(chan_);
    rmt_del_channel(chan_);
    chan_ = nullptr;
}

void PulseCapture::startReceive() {
    rxCfg_ = {};
    rxCfg_.signal_range_min_ns = 3000;                       // hardware glitch filter (max ~3.2 us)
    rxCfg_.signal_range_max_ns = cp_.idleUs * 1000UL;        // end of package (OOK) / flush (FSK)
    rxCfg_.flags.en_partial_rx = 1;                          // long receptions come piece by piece
    armFailed_ = false;
    needArm_ = false;
    if (rmt_receive(chan_, chunk_, CHUNK_SYM * sizeof(rmt_symbol_word_t), &rxCfg_) != ESP_OK) armFailed_ = true;
}

// ISR (RMT RX interrupt): copy the symbols into the ring, note an anchor with the
// time. At the end of a package only flag it and wake the capture task: rmt_receive()
// is flash code here and must not run from an ISR. No allocation, no logging,
// internal RAM only.
bool IRAM_ATTR PulseCapture::onRecv(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t* ed, void* user) {
    PulseCapture* c = (PulseCapture*)user;
    const crumb::Slot slot = c->radio_->index() ? crumb::SlotIsrRmt868 : crumb::SlotIsrRmt433;
    Crumb::mark(slot, crumb::StepIsrEnter, ed->num_symbols);
    uint32_t h = c->symHead_;
    for (size_t i = 0; i < ed->num_symbols; i++) c->sym_[h++ % SYM_N] = ed->received_symbols[i];
    c->symHead_ = h;
    const uint32_t a = c->ancHead_;
    Anchor& an = c->anc_[a % ANC_N];
    an.head = h;
    const uint32_t now = (uint32_t)esp_timer_get_time();
    an.tUs = now;
    an.last = ed->flags.is_last ? 1 : 0;
    c->ancHead_ = a + 1;
    BaseType_t woken = pdFALSE;
    if (ed->flags.is_last) {
        c->lastEndUs_ = now;
        c->needArm_ = true;
        if (s_task) vTaskNotifyGiveFromISR(s_task, &woken);
    }
    Crumb::mark(slot, crumb::StepIsrExit, ed->flags.is_last);
    return woken == pdTRUE;
}

void PulseCapture::armIfNeeded() {
    if (!needArm_ || !chan_) return;
    if (xSemaphoreTake(mtx_, 0) != pdTRUE) return;   // profile switch: resume() arms anyway
    if (needArm_ && !paused_) {
        needArm_ = false;
        const uint32_t d = (uint32_t)esp_timer_get_time() - lastEndUs_;
        if (d > st_.armDelayMaxUs) st_.armDelayMaxUs = d;
        if (rmt_receive(chan_, chunk_, CHUNK_SYM * sizeof(rmt_symbol_word_t), &rxCfg_) != ESP_OK) armFailed_ = true;
    }
    xSemaphoreGive(mtx_);
}

void PulseCapture::pause() {
    if (!mtx_) return;
    xSemaphoreTake(mtx_, portMAX_DELAY);   // first the lock: rearm() replaces chan_ under it
    if (!paused_) {
        paused_ = true;
        pausedMs_ = millis();
        Crumb::event(crumb::SlotProfiles, crumb::StepRmtDisable, radio_->index());
        if (chan_) rmt_disable(chan_);
    }
    needArm_ = false;
    pending_ = false;
    framer_.reset();
    receiving_ = false;
    xSemaphoreGive(mtx_);
}

void PulseCapture::resume(const capture::CaptureParams& cp, const RxMeta& meta) {
    if (!mtx_) return;
    xSemaphoreTake(mtx_, portMAX_DELAY);
    if (sqIndex_ >= 0) profSquelch_[sqIndex_] = squelch_.save(pausedMs_);
    const uint32_t nowMs = millis();
    sqIndex_ = meta.profile < 0 || meta.profile >= RX_PROFILE_COUNT ? -1
               : cp.squelchSlot ? RX_PROFILE_COUNT + cp.squelchSlot - 1 : meta.profile;
    squelch_.setLimits(cp.squelchHigh, cp.squelchMax);
    squelch_.restore(sqIndex_ >= 0 ? profSquelch_[sqIndex_] : capture::Squelch::State{}, nowMs);
    sqNextMs_ = nowMs + 2000;   // trains of the previous profile may still be in the decoder
    sqHaveBase_ = false;
    cp_ = cp;
    meta_ = meta;
    symTail_ = symHead_;           // nothing captured before the switch belongs to this profile
    ancTail_ = ancHead_;
    pkgStart_ = segHead_;
    pending_ = false;
    framer_.reset();
    noise_.reset();
    receiving_ = false;
    lastAnchorMs_ = millis();
    Crumb::event(crumb::SlotProfiles, crumb::StepRmtEnable, radio_->index());
    if (chan_ || createChannel()) {
        rmt_enable(chan_);
        Crumb::mark(crumb::SlotProfiles, crumb::StepRmtReceive, radio_->index());
        startReceive();
    }
    paused_ = false;
    packetMode = false;
    xSemaphoreGive(mtx_);
}

void PulseCapture::setSensitivity(int level) {
    if (level < 0 || level > 3) level = 1;
    level_ = level;
    noise_.setDelta(3 + 3 * level);
}

// Supervisor: noise alone ends OOK packages every few seconds and keeps FSK flushing
// continuously, so a capture that stays silent is stuck (failed re-arm, driver state,
// GPIO routing changed by the wM-Bus interrupt). Recreate the channel.
void PulseCapture::rearm(const char* why) {
    Crumb::event(crumb::SlotCapture, crumb::StepRmtDelete, radio_->index());
    deleteChannel();
    Crumb::mark(crumb::SlotCapture, crumb::StepRmtCreate, radio_->index());
    if (!createChannel()) return;
    Crumb::mark(crumb::SlotCapture, crumb::StepRmtEnable, radio_->index());
    rmt_enable(chan_);
    symTail_ = symHead_;
    ancTail_ = ancHead_;
    pkgStart_ = segHead_;
    startReceive();
    lastAnchorMs_ = millis();
    st_.rearms++;
    Serial.printf("[RF] Erfassung %s neu gestartet (%s, %lu)\n", radio_->name(), why, (unsigned long)st_.rearms);
}

void PulseCapture::appendSeg(uint8_t level, uint32_t dur, uint32_t endUs) {
    Seg& s = seg_[segHead_ % SEG_N];
    s.level = level;
    s.dur = dur;
    s.endUs = endUs;
    segHead_++;
    lastSegEndUs_ = endUs;
}

// Symbols between two anchors end at the anchor time (minus the idle period that
// ended the package). Times are reconstructed backwards from there.
void PulseCapture::drainSymbols(uint32_t nowUs) {
    if (symHead_ - symTail_ > SYM_N) {           // ISR lapped the task
        st_.overflow++;
        symTail_ = symHead_ - SYM_N / 2;
        ancTail_ = ancHead_;
        pkgStart_ = segHead_;
        return;
    }
    if (ancHead_ - ancTail_ > ANC_N) ancTail_ = ancHead_ - ANC_N / 2;
    while (ancTail_ != ancHead_) {
        const Anchor an = anc_[ancTail_ % ANC_N];
        ancTail_++;
        lastAnchorMs_ = millis();
        const uint32_t from = symTail_, to = an.head;
        if (after(from, to)) continue;
        st_.symbols += to - from;
        // total duration of this block, to place its segments in time
        uint32_t total = 0;
        for (uint32_t k = from; k != to; k++) {
            const rmt_symbol_word_t& s = sym_[k % SYM_N];
            total += s.duration0 + s.duration1;
        }
        uint32_t t = an.tUs - (an.last ? cp_.idleUs : 0) - total;
        for (uint32_t k = from; k != to; k++) {
            const rmt_symbol_word_t& s = sym_[k % SYM_N];
            if (!s.duration0) break;
            t += s.duration0;
            appendSeg(s.level0, s.duration0, t);
            if (!s.duration1) break;
            t += s.duration1;
            appendSeg(s.level1, s.duration1, t);
        }
        symTail_ = to;
        if (an.last && cp_.ook) finishOokPackage();
    }
}

int PulseCapture::rssiPeak(uint32_t fromUs, uint32_t toUs) const {
    int peak = -128;
    for (uint32_t k = 0; k < RSSI_N && k < rhHead_; k++) {
        const RssiSample& s = rh_[(rhHead_ - 1 - k) % RSSI_N];
        if (after(fromUs, s.tUs)) break;                       // older than the window
        if (!after(s.tUs, toUs) && s.rssi > peak) peak = s.rssi;
    }
    return peak;
}

void PulseCapture::finishOokPackage() {
    const uint32_t n = segHead_ - pkgStart_;
    const uint32_t first = n > SEG_N ? segHead_ - SEG_N : pkgStart_;
    pkgStart_ = segHead_;
    if (!n) return;
    st_.frames++;
    unsigned m = 0;
    for (uint32_t k = first; k != segHead_ && m < SEG_N; k++) {
        const Seg& s = seg_[k % SEG_N];
        lv_[m] = s.level;
        du_[m++] = s.dur;
    }
    const Seg& f = seg_[first % SEG_N];
    const uint32_t startUs = f.endUs - f.dur, endUs = lastSegEndUs_;
    // RSSI is sampled every ms: allow 2 ms on both sides (review 02 B6)
    const int peak = rssiPeak(startUs - 2000, endUs + 2000);
    const bool below = peak < threshold();
    if (below) st_.belowLevel++;
    if (!capture::levelPass(peak, threshold(), cp_.levelGate)) return;
    if (below) st_.softPass++;
    submit(m, peak, below);
}

void PulseCapture::finishFskTelegram(uint32_t winStart, uint32_t winEnd, int peak) {
    // walk back to the first segment that ends inside the window
    uint32_t k = segHead_, cnt = 0;
    while (cnt < SEG_N - 1 && k != 0) {
        const Seg& s = seg_[(k - 1) % SEG_N];
        if (!after(s.endUs, winStart)) break;
        k--;
        cnt++;
    }
    unsigned m = 0;
    for (; k != segHead_ && m < SEG_N; k++) {
        const Seg& s = seg_[k % SEG_N];
        if (after(s.endUs, winEnd)) break;
        lv_[m] = s.level;
        du_[m++] = s.dur;
    }
    submit(m, peak, false);
}

void PulseCapture::submit(unsigned m, int peak, bool below) {
    pulse_data_t* p = (pulse_data_t*)heap_caps_calloc(1, sizeof(pulse_data_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return;
    uint32_t totalUs = 0;
    const unsigned n = capture::buildTrain(lv_, du_, m, cp_, p->pulse, p->gap, PD_MAX_PULSES, cp_.idleUs, totalUs);
    st_.lastPulses = n;
    st_.lastPeak = peak;
    const bool is868 = radio_->index() == 1;
    if (n < cp_.minPairs) {
        st_.tooShort++;
        if (is868) rfTrace868('I', totalUs, n, peak, threshold(), noise_.average(), "");
        free(p);
        return;
    }
    p->num_pulses = n;
    p->sample_rate = 1000000;
    p->signalDuration = totalUs;
    RxMeta m2 = meta_;
    m2.rssi = peak;
    m2.noise = noise_.average();
    m2.freqEst = cp_.ook ? 0x7FFF : freqEst_;
    m2.belowLevel = below ? 1 : 0;
    static uint32_t trainNo = 0;   // only the capture task gets here
    m2.train = ++trainNo;
    m2.rxMs = millis();
    st_.accepted++;
    Crumb::mark(crumb::SlotCapture, crumb::StepCapSubmit, n);
    if (is868) rfTrace868('Q', totalUs, n, peak, threshold(), noise_.average(), "");
    decoderSubmit(p, m2);
}

void PulseCapture::service(uint32_t nowUs) {
    if (!chan_ || paused_) return;
    if (xSemaphoreTake(mtx_, 0) != pdTRUE) return;   // a profile switch is in progress
    if (paused_) { xSemaphoreGive(mtx_); return; }
    const uint32_t t0 = micros();
    tick_++;
    int r;
    Crumb::mark(crumb::SlotCapture, crumb::StepCapRssi, radio_->index());
    if (radio_->tryReadRssi(r)) {
        rssi = r;
        if (r > framePeak) framePeak = r;
        frameSum += r;
        frameN++;
        rh_[rhHead_ % RSSI_N] = {nowUs, (int8_t)(r < -128 ? -128 : r > 127 ? 127 : r)};
        rhHead_++;
        const int thr = threshold();
        if (r > thr) lastAboveUs_ = nowUs;
        if (cp_.ook) {
            receiving_ = nowUs - lastAboveUs_ < 40000;   // RSSI-driven, 40 ms hangover
        } else {
            const auto ev = framer_.tick(nowUs, r, thr, cp_);
            if (framer_.active() && (tick_ & 3) == 0) freqEst_ = radio_->readFreqEst();
            if (ev == capture::CarrierFramer::Event::Start) {
                st_.frames++;
            } else if (ev == capture::CarrierFramer::Event::End) {
                pending_ = true;
                pendStart_ = framer_.startUs() - cp_.preTriggerUs;
                pendEnd_ = framer_.endUs() + 1500;   // RSSI is sampled every ms: 500 us could cut the last bits
                pendPeak_ = framer_.peak();
                pendSince_ = nowUs;
            } else if (ev == capture::CarrierFramer::Event::Abort) {
                st_.aborted++;
                if (radio_->index() == 1)
                    rfTrace868('A', framer_.endUs() - framer_.startUs(), 0, framer_.peak(), thr,
                               noise_.average(), "abort>250ms");
            }
            receiving_ = framer_.active();
        }
        noise_.sample(r, receiving_);
    }
    Crumb::mark(crumb::SlotCapture, crumb::StepCapDrain, radio_->index());
    drainSymbols(nowUs);
    // Noise squelch: once per second, from the undecoded trains of this radio's lane
    const uint32_t nowMs = millis();
    if ((int32_t)(nowMs - sqNextMs_) >= 0) {
        const uint32_t cnt = linkraUnparsed.count[radio_->index()];
        if (sqHaveBase_) {
            const int before = squelch_.db();
            if (squelch_.update(cnt - sqLastCount_, nowMs) > before)
                Serial.printf("[RF] %s %s: Rauschsperre +%d dB (%lu undekodierbare Züge/s)\n", radio_->name(),
                              meta_.profile >= 0 ? RX_PROFILES[meta_.profile].id : "?", squelch_.db(),
                              (unsigned long)(cnt - sqLastCount_));
        }
        sqLastCount_ = cnt;
        sqHaveBase_ = true;
        sqNextMs_ = nowMs + 1000;
    }
    // FSK: wait until the ring covers the end of the telegram (partial RMT blocks
    // arrive when a chunk is full), at most 40 ms
    if (pending_ && (!after(pendEnd_, lastSegEndUs_) || nowUs - pendSince_ > 40000)) {
        pending_ = false;
        Crumb::mark(crumb::SlotCapture, crumb::StepCapFsk, radio_->index());
        finishFskTelegram(pendStart_, pendEnd_, pendPeak_);
    }
    if (needArm_ && !paused_) {   // missed wake-up (should not happen): arm here
        needArm_ = false;
        if (rmt_receive(chan_, chunk_, CHUNK_SYM * sizeof(rmt_symbol_word_t), &rxCfg_) != ESP_OK) armFailed_ = true;
    }
    if (armFailed_) rearm("rmt_receive");
    else if (millis() - lastAnchorMs_ > 30000UL) rearm("still");   // receiver noise toggles GDO0 every few s
    const uint32_t us = micros() - t0;
    if (us > st_.maxLoopUs) st_.maxLoopUs = us;
    xSemaphoreGive(mtx_);
}

// ---- capture task ----------------------------------------------------------
static PulseCapture* s_caps = nullptr;
static int s_n = 0;

static void publishFrame() {
    // 5 Hz level frame for the web UI (radar / waterfall); field names unchanged
    int pk[2] = {-128, -128}, mean[2] = {-128, -128}, avg[2] = {-128, -128}, th[2] = {-128, -128};
    int rx = 0, wm = 0;
    for (int i = 0; i < s_n && i < 2; i++) {
        PulseCapture& c = s_caps[i];
        pk[i] = c.framePeak;
        mean[i] = c.frameN ? (int)(c.frameSum / c.frameN) : -128;
        avg[i] = c.noiseFloor();
        th[i] = c.threshold();
        if (c.receiving()) rx |= 1 << i;
        if (c.packetMode) wm = 1;
        c.framePeak = -128;
        c.frameSum = 0;
        c.frameN = 0;
    }
    char js[200];
    snprintf(js, sizeof(js),
             "{\"t\":%lu,\"p433\":%d,\"m433\":%d,\"p868\":%d,\"m868\":%d,"
             "\"avg433\":%d,\"avg868\":%d,\"th433\":%d,\"th868\":%d,\"rx\":%d,\"wm\":%d}",
             (unsigned long)millis(), pk[0], mean[0], pk[1], mean[1], avg[0], avg[1], th[0], th[1], rx, wm);
    EventBus::getInstance().publish(SystemEvent::RF_RSSI_UPDATE, String(js));
}

static void captureTask(void*) {
    uint32_t lastFrame = 0;
    for (;;) {
        const uint32_t nowUs = (uint32_t)esp_timer_get_time();
        for (int i = 0; i < s_n; i++) {
            Crumb::mark(crumb::SlotCapture, crumb::StepCapService, i);
            s_caps[i].service(nowUs);
        }
        if (millis() - lastFrame >= 200) {
            lastFrame = millis();
            Crumb::mark(crumb::SlotCapture, crumb::StepCapPublish);
            publishFrame();
        }
        Crumb::mark(crumb::SlotCapture, crumb::StepCapSleep);
        // Sleep until the next tick, but re-arm a receiver at once when its ISR
        // reports the end of a package (the next telegram may follow within ms).
        const TickType_t tick = xTaskGetTickCount();
        do {
            ulTaskNotifyTake(pdTRUE, 1);
            for (int i = 0; i < s_n; i++) s_caps[i].armIfNeeded();
        } while (xTaskGetTickCount() == tick);
    }
}

void PulseCapture::startTask(PulseCapture* caps, int n) {
    s_caps = caps;
    s_n = n;
    // Core 0 (WiFi shares it, the decoder runs on core 1); above the decoder priority
    xTaskCreatePinnedToCore(captureTask, "rfCapture", 6144, nullptr, 3, &s_task, 0);
}
