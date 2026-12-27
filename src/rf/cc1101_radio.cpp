#include "cc1101_radio.h"

// Same clock as RadioLib: a different frequency makes every beginTransaction()
// recompute the clock divider, which cost ~10 ms per switch.
static const SPISettings kSpi(2000000, MSBFIRST, SPI_MODE0);

bool Cc1101Radio::begin() {
    if (!mtx_) mtx_ = xSemaphoreCreateRecursiveMutex();
    Lock l(*this);
    spi_ = new SPIClass(pins_.spiHost);
    spi_->begin(pins_.sck, pins_.miso, pins_.mosi, pins_.cs);
    mod_ = new Module(pins_.cs, pins_.gdo0, RADIOLIB_NC, pins_.gdo0, *spi_);
    radio_ = new CC1101(mod_);
    const int16_t st = radio_->begin();
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("[RF] Modul %s: antwortet nicht (RadioLib %d) – deaktiviert\n", name_, st);
        ok_ = false;
        return false;
    }
    radio_->setCrcFiltering(false);
    radio_->disableSyncWordFiltering(false);
    ok_ = true;
    Serial.printf("[RF] Modul %s: CC1101 Version 0x%02X (SPI%d, CS %d, GDO0 %d)\n", name_, status(0x31),
                  pins_.spiHost == FSPI ? 2 : 3, pins_.cs, pins_.gdo0);
    return true;
}

int16_t Cc1101Radio::configureAsync(const RxProfile& p) {
    if (!ok_) return -1;
    Lock l(*this);
    const bool ook = p.mod == RxMod::OOK;
    int16_t err = RADIOLIB_ERR_NONE;
    auto chk = [&err](int16_t s) { if (s != RADIOLIB_ERR_NONE && err == RADIOLIB_ERR_NONE) err = s; };
    radio_->standby();
    chk(radio_->setOOK(ook));
    if (!ook) chk(radio_->setFrequencyDeviation(p.devKHz));
    chk(radio_->setBitRate(p.bitrateKbps));
    chk(radio_->setRxBandwidth(p.bwKHz));
    chk(radio_->setFrequency(p.freqMHz));
    radio_->standby();
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_PKTLEN, 0));
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_FSCTRL1, p.fsctrl1));
    // FOC: off for OOK, on (gate off, +-BW/4) for FSK so offset carriers are tracked
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_FOCCFG, ook ? 0x18 : 0x1A));
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_AGCCTRL2, p.agc2));
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_AGCCTRL1, p.agc1));
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_AGCCTRL0, p.agc0));
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_FREND1, p.frend1));
    // Calibrate the synthesizer on every IDLE->RX. A power-cycled CC1101 boots with
    // FS_AUTOCAL off and is practically deaf until this is set again.
    chk(mod_->SPIsetRegValue(RADIOLIB_CC1101_REG_MCSM0, 0x18));
    chk(radio_->receiveDirectAsync());
    freqMHz_ = p.freqMHz;
    snapshotRegs();
    if (err != RADIOLIB_ERR_NONE) Serial.printf("[RF] %s: Profil %s Konfigurationsfehler %d\n", name_, p.id, err);
    return err;
}

bool Cc1101Radio::setFrequency(float mhz) {
    if (!ok_) return false;
    Lock l(*this);
    radio_->standby();
    const bool ok = radio_->setFrequency(mhz) == RADIOLIB_ERR_NONE;
    radio_->receiveDirectAsync();
    if (ok) freqMHz_ = mhz;
    snapshotRegs();
    return ok;
}

bool Cc1101Radio::setBandwidth(float kHz) {
    if (!ok_) return false;
    Lock l(*this);
    radio_->standby();
    const bool ok = radio_->setRxBandwidth(kHz) == RADIOLIB_ERR_NONE;
    radio_->receiveDirectAsync();
    snapshotRegs();
    return ok;
}

void Cc1101Radio::select() {
    const uint32_t t0 = micros();
    spi_->beginTransaction(kSpi);
    spiTxnUs = micros() - t0;
    digitalWrite(pins_.cs, LOW);   // crystal runs in RX/IDLE: chip is always ready
}

void Cc1101Radio::release() {
    digitalWrite(pins_.cs, HIGH);
    spi_->endTransaction();
}

uint8_t Cc1101Radio::readReg(uint8_t reg) {
    if (!ok_) return 0;
    Lock l(*this);
    return mod_->SPIreadRegister(reg);
}

void Cc1101Radio::writeReg(uint8_t reg, uint8_t value) {
    if (!ok_) return;
    Lock l(*this);
    mod_->SPIwriteRegister(reg, value);
}

bool Cc1101Radio::setReg(uint8_t reg, uint8_t value) {
    if (!ok_) return false;
    Lock l(*this);
    return mod_->SPIsetRegValue(reg, value) == RADIOLIB_ERR_NONE;
}

uint8_t Cc1101Radio::status(uint8_t reg) {
    if (!ok_) return 0;
    Lock l(*this);
    select();
    spi_->transfer(reg | 0xC0);
    const uint8_t v = spi_->transfer(0);
    release();
    return v;
}

void Cc1101Radio::strobe(uint8_t cmd) {
    if (!ok_) return;
    Lock l(*this);
    select();
    spi_->transfer(cmd);
    release();
}

void Cc1101Radio::readFifo(uint8_t* buf, uint8_t n) {
    if (!ok_) return;
    Lock l(*this);
    select();
    spi_->transfer(0xFF);   // burst read RX FIFO
    for (uint8_t i = 0; i < n; i++) buf[i] = spi_->transfer(0);
    release();
}

int Cc1101Radio::readRssi() { return toDbm(status(0x34)); }

bool Cc1101Radio::tryReadRssi(int& dbm) {
    if (!ok_ || !tryLock(0)) return false;
    select();
    spi_->transfer(0x34 | 0xC0);
    const uint8_t raw = spi_->transfer(0);
    release();
    unlock();
    dbm = toDbm(raw);
    return true;
}

int8_t Cc1101Radio::readFreqEst() { return (int8_t)status(0x32); }

static const uint8_t kWatch[9] = {0x02 /*IOCFG0*/, 0x08 /*PKTCTRL0*/, 0x0D, 0x0E, 0x0F /*FREQ*/,
                                  0x10 /*MDMCFG4*/, 0x12 /*MDMCFG2*/, 0x18 /*MCSM0*/, 0x1B /*AGCCTRL2*/};
static const char* const kWatchName[9] = {"IOCFG0", "PKTCTRL0", "FREQ2", "FREQ1", "FREQ0",
                                          "MDMCFG4", "MDMCFG2", "MCSM0", "AGCCTRL2"};

void Cc1101Radio::snapshotRegs() {
    if (!ok_) return;
    Lock l(*this);
    for (int i = 0; i < 9; i++) snap_[i] = mod_->SPIreadRegister(kWatch[i]);
    snapValid_ = true;
}

bool Cc1101Radio::checkRegs() {
    if (!ok_ || !snapValid_) return true;
    Lock l(*this);
    for (int i = 0; i < 9; i++) {
        const uint8_t v = mod_->SPIreadRegister(kWatch[i]);
        if (v == snap_[i]) continue;
        if (mod_->SPIreadRegister(kWatch[i]) == snap_[i]) continue;   // one corrupted read does not count
        regErrors++;
        snprintf(regErrorLast, sizeof regErrorLast, "%s soll %02X ist %02X (%lus)", kWatchName[i], snap_[i], v,
                 (unsigned long)(millis() / 1000));
        return false;
    }
    return true;
}

void Cc1101Radio::saveRegs() {
    if (!ok_ || saved_) return;
    Lock l(*this);
    for (uint8_t r = 0; r < 0x2F; r++) savedRegs_[r] = mod_->SPIreadRegister(r);
    saved_ = true;
}

void Cc1101Radio::restoreRegs() {
    if (!ok_ || !saved_) return;
    Lock l(*this);
    for (uint8_t r = 0; r < 0x2F; r++) mod_->SPIwriteRegister(r, savedRegs_[r]);
    saved_ = false;
}

bool Cc1101Radio::restoreRegsVerified() {
    if (!ok_ || !saved_) return false;
    Lock l(*this);
    for (uint8_t r = 0; r < 0x2F; r++) {
        if (r >= 0x29 && r <= 0x2B) continue;   // FSTEST, PTEST, AGCTEST: do not write (datasheet), AGCTEST reads back changing
        bool ok = false;
        uint8_t got = 0;
        for (int i = 0; i < 3 && !ok; i++) {
            mod_->SPIwriteRegister(r, savedRegs_[r]);
            got = mod_->SPIreadRegister(r);
            ok = got == savedRegs_[r];
        }
        if (!ok) {
            Serial.printf("[RF] Spektrum: %s Register %02X soll %02X ist %02X\n", name_, r, savedRegs_[r], got);
            return false;
        }
    }
    saved_ = false;
    return true;
}
