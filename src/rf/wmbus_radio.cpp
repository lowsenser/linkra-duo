#include "wmbus_radio.h"
#include "../core/breadcrumb.h"

#include <esp_heap_caps.h>

void WmbusRadio::ErrStats::note(const wmbus::Frame& f, int rssi, int lqi, int fest) {
    const int ok = f.ok ? 0 : 1;
    rssiSum[ok] += rssi;
    lqiSum[ok] += lqi;
    festSum[ok] += fest;
    n[ok]++;
    if (f.ok) return;
    const int m = f.mode == wmbus::Mode::T1 ? 0 : f.mode == wmbus::Mode::C1A ? 1 : 2;
    kind[m][(int)f.errKind]++;
    if (f.errKind == wmbus::ErrKind::Crc && f.errAt >= 0) crcBlock[f.errAt < 7 ? f.errAt : 7]++;
}

void WmbusRadio::begin(Cc1101Radio& radio, FrameSink sink, FailHook fail) {
    radio_ = &radio;
    sink_ = sink;
    fail_ = fail;
    // Dedicated drain task on core 1 (core 0 carries WiFi and the capture task);
    // the 64-byte FIFO overflows ~5 ms after the threshold interrupt.
    xTaskCreatePinnedToCore(taskFunc, "wmbus", 6144, this, 22, &task_, 1);
}

void WmbusRadio::enter(const RxProfile& p, int profileIdx) {
    if (!radio_ || !radio_->ok()) return;
    Cc1101Radio::Lock l(*radio_);
    CC1101* r = radio_->radio();
    radio_->saveRegs();
    r->standby();
    r->setOOK(false);
    r->setFrequency(p.freqMHz);
    r->setBitRate(p.bitrateKbps);
    r->setFrequencyDeviation(p.devKHz);
    r->setRxBandwidth(p.bwKHz);
    // Packet engine: sync 0x543D (16/16), infinite length, no CRC/whitening/address, FIFO mode
    radio_->writeReg(RADIOLIB_CC1101_REG_IOCFG0, 0x01);   // GDO0: RX FIFO >= threshold or end of packet
    radio_->writeReg(RADIOLIB_CC1101_REG_IOCFG2, 0x2E);
    radio_->writeReg(RADIOLIB_CC1101_REG_FIFOTHR, 0x40);  // RX threshold 4 bytes, ADC retention
    radio_->writeReg(RADIOLIB_CC1101_REG_SYNC1, 0x54);
    radio_->writeReg(RADIOLIB_CC1101_REG_SYNC0, 0x3D);
    radio_->writeReg(RADIOLIB_CC1101_REG_PKTLEN, 0xFF);
    radio_->writeReg(RADIOLIB_CC1101_REG_PKTCTRL1, 0x00);
    radio_->writeReg(RADIOLIB_CC1101_REG_PKTCTRL0, 0x02);
    radio_->setReg(RADIOLIB_CC1101_REG_MDMCFG2, 0x02);    // 2-FSK, no Manchester, 16/16 sync
    radio_->writeReg(RADIOLIB_CC1101_REG_MCSM1, 0x00);    // back to IDLE after packet
    radio_->writeReg(RADIOLIB_CC1101_REG_MCSM0, 0x18);    // autocal IDLE->RX
    radio_->writeReg(RADIOLIB_CC1101_REG_FOCCFG, 0x2E);
    radio_->writeReg(RADIOLIB_CC1101_REG_BSCFG, 0xBF);    // data-rate offset compensation (meter clocks drift)
    radio_->writeReg(RADIOLIB_CC1101_REG_AGCCTRL2, 0x43);
    radio_->writeReg(RADIOLIB_CC1101_REG_AGCCTRL1, 0x09);
    radio_->writeReg(RADIOLIB_CC1101_REG_AGCCTRL0, 0xB5);
    radio_->writeReg(RADIOLIB_CC1101_REG_FREND1, 0xB6);
    // Registers the previous async profile used to leave behind (review 04 M6)
    radio_->writeReg(RADIOLIB_CC1101_REG_FSCTRL1, p.fsctrl1);
    radio_->writeReg(RADIOLIB_CC1101_REG_FSCTRL0, 0x00);
    radio_->writeReg(RADIOLIB_CC1101_REG_MDMCFG1, 0x22);
    radio_->writeReg(RADIOLIB_CC1101_REG_MDMCFG0, 0xF8);
    if (strcmp(p.id, "wmbus-ref") == 0) {
        // Reference set (culfw rf_mbus T-mode / TI DN022): 103 kBaud, 38 kHz deviation,
        // 15/16 sync bits + carrier sense against noise syncs.
        radio_->writeReg(RADIOLIB_CC1101_REG_MDMCFG4, 0x5C);
        radio_->writeReg(RADIOLIB_CC1101_REG_MDMCFG3, 0x04);
        radio_->writeReg(RADIOLIB_CC1101_REG_DEVIATN, 0x44);
        radio_->setReg(RADIOLIB_CC1101_REG_MDMCFG2, 0x05);
    }
    radio_->strobe(RADIOLIB_CC1101_CMD_IDLE);
    radio_->strobe(RADIOLIB_CC1101_CMD_FLUSH_RX);
    radio_->strobe(RADIOLIB_CC1101_CMD_RX);
    len_ = want_ = 0;
    profile_ = profileIdx;
    active_ = true;
    // No pinMode() here: it would reroute the pin away from the RMT capture.
    attachInterruptArg(digitalPinToInterrupt(radio_->gdo0()), fifoIsr, this, RISING);
}

void WmbusRadio::leave() {
    if (!radio_ || !radio_->regsSaved()) { active_ = false; return; }
    Cc1101Radio::Lock l(*radio_);
    active_ = false;
    detachInterrupt(digitalPinToInterrupt(radio_->gdo0()));
    radio_->strobe(RADIOLIB_CC1101_CMD_IDLE);
    radio_->strobe(RADIOLIB_CC1101_CMD_FLUSH_RX);
    radio_->restoreRegs();
}

void IRAM_ATTR WmbusRadio::fifoIsr(void* arg) {
    WmbusRadio* w = (WmbusRadio*)arg;
    BaseType_t woken = pdFALSE;
    Crumb::mark(crumb::SlotIsrWmbus, crumb::StepIsrEnter);
    w->stats.isr++;
    w->stats.isrUs = micros();
    if (w->task_) vTaskNotifyGiveFromISR(w->task_, &woken);
    Crumb::mark(crumb::SlotIsrWmbus, crumb::StepIsrExit);
    if (woken) portYIELD_FROM_ISR();
}

void WmbusRadio::taskFunc(void* arg) {
    WmbusRadio* w = (WmbusRadio*)arg;
    for (;;) {
        if (!w->active_) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)); continue; }
        Crumb::mark(crumb::SlotWmbus, crumb::StepWait);
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50))) {
            w->stats.wakes++;
            w->stats.wakeUs = micros() - w->stats.isrUs;
        }
        const uint32_t t0 = millis();
        Crumb::mark(crumb::SlotWmbus, crumb::StepWmPoll);
        // Yield between FIFO reads: 1 ms = ~12 bytes of a 64-byte FIFO. Busy-waiting
        // here starved the scheduler, the decoder and the web server on core 1.
        while (w->active_ && w->poll() && millis() - t0 < 200) vTaskDelay(1);
    }
}

void WmbusRadio::restart() {
    radio_->strobe(RADIOLIB_CC1101_CMD_IDLE);
    radio_->strobe(RADIOLIB_CC1101_CMD_FLUSH_RX);
    radio_->strobe(RADIOLIB_CC1101_CMD_RX);
    len_ = 0;
    want_ = 0;
}

bool WmbusRadio::poll() {
    Cc1101Radio::Lock l(*radio_);
    if (!active_) return false;
    const int profileIdx = profile_;
    if (len_ == 0 && millis() - lastDiag_ > 1000 && !digitalRead(radio_->gdo0())) {   // only while idle
        lastDiag_ = millis();
        stats.version = radio_->status(0x31);
        stats.marc = radio_->status(0x35) & 0x1F;
        stats.rxbytes = radio_->status(0x3B);
        stats.pktctrl0 = radio_->readReg(RADIOLIB_CC1101_REG_PKTCTRL0);
        stats.mdmcfg2 = radio_->readReg(RADIOLIB_CC1101_REG_MDMCFG2);
        stats.iocfg0 = radio_->readReg(RADIOLIB_CC1101_REG_IOCFG0);
        stats.mdmcfg4 = radio_->readReg(RADIOLIB_CC1101_REG_MDMCFG4);
        stats.mdmcfg3 = radio_->readReg(RADIOLIB_CC1101_REG_MDMCFG3);
        stats.deviatn = radio_->readReg(RADIOLIB_CC1101_REG_DEVIATN);
        stats.freq2 = radio_->readReg(RADIOLIB_CC1101_REG_FREQ2);
        stats.freq1 = radio_->readReg(RADIOLIB_CC1101_REG_FREQ1);
        stats.freq0 = radio_->readReg(RADIOLIB_CC1101_REG_FREQ0);
    }
    // CC1101 errata: RXBYTES can be wrong if read while it changes. While a frame
    // streams it changes every 80 us, so read twice and take the lower value.
    const uint32_t tSpi = micros();
    uint8_t n = radio_->status(0x3B);
    stats.spiUs = micros() - tSpi;
    const uint8_t n2 = radio_->status(0x3B);
    if ((n & 0x7F) > (n2 & 0x7F)) n = (n & 0x80) | (n2 & 0x7F);
    if (len_ == 0 && n) { stats.firstRx = n; stats.latencyUs = micros() - stats.isrUs; }
    if (n & 0x80) { stats.overflow++; restart(); return false; }
    n &= 0x7F;
    if (n > stats.maxFill) stats.maxFill = n;
    if (n == 0) {
        if (len_ && micros() - lastByteUs_ > 30000) {   // frame stalled
            stats.bad++;
            snprintf(stats.lastError, sizeof stats.lastError, "Abbruch nach %u Bytes", (unsigned)len_);
            if (fail_) fail_(profileIdx);
            restart();
        }
        return len_ > 0;
    }
    if (len_ == 0) {
        stats.syncs++;
        const uint8_t r = radio_->status(0x34);
        rssiAtSync_ = r >= 128 ? ((int)r - 256) / 2 - 74 : r / 2 - 74;
        lqi_ = radio_->status(0x33) & 0x7F;
        freqEst_ = (int8_t)radio_->status(0x32);   // FREQEST: offset in steps of fXOSC/2^14 (~1.59 kHz)
    }
    // Leave one byte in the FIFO while receiving (CC1101 errata on last-byte reads)
    uint8_t take = n > 1 ? n - 1 : n;
    if (want_ && len_ + n >= want_) take = n;
    if (len_ + take > sizeof(buf_)) take = sizeof(buf_) - len_;
    radio_->readFifo(buf_ + len_, take);
    len_ += take;
    lastByteUs_ = micros();
    if (!want_ && len_ >= 3) {
        wmbus::Mode mode;
        want_ = wmbus::expectedRawLength(buf_, len_, mode);
        if (!want_) {   // sync matched noise
            err.start++;
            stats.bad++;
            snprintf(stats.lastError, sizeof stats.lastError, "ungültiger Rahmenanfang");
            restart();
            return false;
        }
    }
    if (want_ && len_ >= want_) {
        wmbus::Frame f = wmbus::decode(buf_, want_);
        // Re-arm first: a meter's next telegram must not hit a stopped FIFO (review 04 H3)
        restart();
        err.note(f, rssiAtSync_, lqi_, freqEst_);
        if (f.ok) {
            stats.ok++;
            std::string js = wmbus::toJson(f, rssiAtSync_, lqi_);
            js.pop_back();   // add gateway metadata to the object
            char meta[160];
            snprintf(meta, sizeof meta, ",\"protocol\":\"Wireless M-Bus %s\",\"frequency\":%.2f}",
                     wmbus::modeName(f.mode), RX_PROFILES[profileIdx >= 0 ? profileIdx : 0].freqMHz);
            js += meta;
            Serial.printf("[wMBus] %s %s %s typ=%s enc=%d rssi=%d\n", wmbus::modeName(f.mode), f.manufacturer.c_str(),
                          f.id.c_str(), wmbus::deviceTypeName(f.type), f.encryption, rssiAtSync_);
            if (sink_) sink_(js.c_str(), profileIdx);
        } else {
            stats.bad++;
            snprintf(stats.lastError, sizeof stats.lastError, "%s", f.error.c_str());
            if (fail_) fail_(profileIdx);
        }
        return false;
    }
    if (len_ >= sizeof(buf_)) { stats.bad++; restart(); return false; }
    return true;
}
