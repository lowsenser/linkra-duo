#pragma once
// One CC1101 module on its own SPI bus. Both radios (433 and 868) are instances of
// this class with their own pins; every SPI access goes through a per-radio lock so
// that the capture task (RSSI), the scheduler (profiles), the wM-Bus task and the
// web diagnostics never interleave on the bus.
#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>

#include "rf_profiles.h"

struct Cc1101Pins {
    uint8_t spiHost;   // FSPI (SPI2) or HSPI (SPI3)
    int8_t cs, sck, miso, mosi, gdo0;
};

class Cc1101Radio {
public:
    Cc1101Radio(uint8_t index, const char* name, const Cc1101Pins& pins) : idx_(index), name_(name), pins_(pins) {}

    bool begin();                        // SPI + RadioLib, async receive at the profile later
    bool ok() const { return ok_; }
    uint8_t index() const { return idx_; }
    const char* name() const { return name_; }
    int gdo0() const { return pins_.gdo0; }
    int miso() const { return pins_.miso; }
    float frequency() const { return freqMHz_; }

    // RAII guard for multi-step sequences (recursive: methods below lock as well)
    class Lock {
    public:
        explicit Lock(Cc1101Radio& r) : r_(r) { xSemaphoreTakeRecursive(r_.mtx_, portMAX_DELAY); }
        ~Lock() { xSemaphoreGiveRecursive(r_.mtx_); }
    private:
        Cc1101Radio& r_;
    };
    bool tryLock(TickType_t ticks) { return xSemaphoreTakeRecursive(mtx_, ticks) == pdTRUE; }
    void unlock() { xSemaphoreGiveRecursive(mtx_); }

    // Async (pulse) receive with all profile registers; ends in RX. 0 = ok, else RadioLib error.
    int16_t configureAsync(const RxProfile& p);
    bool setFrequency(float mhz);        // keeps all other registers, back to async RX
    bool setBandwidth(float kHz);

    uint8_t readReg(uint8_t reg);        // configuration register
    void writeReg(uint8_t reg, uint8_t value);
    bool setReg(uint8_t reg, uint8_t value);   // write + verify
    uint8_t status(uint8_t reg);         // status register (burst bit)
    void strobe(uint8_t cmd);
    void readFifo(uint8_t* buf, uint8_t n);

    int readRssi();                      // dBm (DN505)
    bool tryReadRssi(int& dbm);          // never waits for the lock (capture task)
    int8_t readFreqEst();                // FREQEST, 1 LSB = 1.587 kHz

    // Register watchdog: detects writes by others (EBYTE kit MCU) or a module power loss
    void snapshotRegs();
    bool checkRegs();                    // true = registers as expected
    uint32_t regErrors = 0;
    char regErrorLast[64] = "";

    // wM-Bus packet mode changes many registers; save/restore the whole set
    void saveRegs();
    void restoreRegs();
    bool restoreRegsVerified();          // every register read back; false = keep the saved set, try again
    bool regsSaved() const { return saved_; }

    CC1101* radio() { return radio_; }
    Module* module() { return mod_; }
    uint32_t spiTxnUs = 0;               // diagnostics: last beginTransaction duration

private:
    void select();
    void release();
    static int toDbm(uint8_t raw) { return raw >= 128 ? ((int)raw - 256) / 2 - 74 : (int)raw / 2 - 74; }

    uint8_t idx_;
    const char* name_;
    Cc1101Pins pins_;
    SPIClass* spi_ = nullptr;
    Module* mod_ = nullptr;
    CC1101* radio_ = nullptr;
    SemaphoreHandle_t mtx_ = nullptr;
    bool ok_ = false;
    float freqMHz_ = 0;
    uint8_t snap_[9];
    bool snapValid_ = false;
    uint8_t savedRegs_[0x2F];
    bool saved_ = false;
};
