#include "iq_spectrum.h"

#include <ArduinoJson.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_private/gdma.h>
#include <esp_private/periph_ctrl.h>
#include <esp_rom_gpio.h>
#include <hal/dma_types.h>
#include <soc/gpio_sig_map.h>
#include <soc/gpio_struct.h>
#include <soc/lcd_cam_struct.h>

#include <algorithm>

namespace {
struct Guard {
    explicit Guard(SemaphoreHandle_t m) : m_(m) { xSemaphoreTake(m_, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(m_); }
    SemaphoreHandle_t m_;
};

constexpr uint8_t GDO_OFF = 0x2E, GDO_IQ = 0x11, GDO_CLOCK = 0x91;   // 0x80: high drive strength
// Receive setup of the measurements (2-FSK, IF 152 kHz, full AGC range); FREQ and MDMCFG4 follow
const uint8_t kRegs[][2] = {
    {0x03, 0x07}, {0x06, 0xFF}, {0x07, 0x00}, {0x08, 0x32}, {0x0B, 0x06}, {0x0C, 0x00}, {0x11, 0x32}, {0x12, 0x00},
    {0x13, 0x02}, {0x14, 0xF8}, {0x15, 0x00}, {0x16, 0x07}, {0x17, 0x00}, {0x18, 0x18}, {0x19, 0x18}, {0x1A, 0x6C},
    {0x1B, 0x07}, {0x1C, 0x00}, {0x1D, 0x91}, {0x21, 0xB6}, {0x22, 0x10}, {0x23, 0xE9}, {0x24, 0x2A}, {0x25, 0x00},
    {0x26, 0x1F}, {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09}};

void put16(uint8_t* p, uint16_t v) { memcpy(p, &v, 2); }
void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
}  // namespace

// Everything that exists only while a module is borrowed
struct IqSpectrum::Hw {
    Cc1101Radio& radio;
    const int gdo2;
    int miso;
    dma_descriptor_t* desc = nullptr;
    uint8_t* rawInt = nullptr;    // short snapshots: BLOCKS x BLOCK, internal
    uint8_t* rawExt = nullptr;    // long snapshots (FFT above 1024): XBLOCKS x XBLOCK, PSRAM
    uint8_t* row = nullptr;       // finished row: time, mean[], peak[]
    int16_t* samples = nullptr;
    float *work = nullptr, *workExt = nullptr, *tables = nullptr;
    gdma_channel_handle_t ch = nullptr;
    bool camOn = false, outputs = false;
    static constexpr int SHORT_N = 1024;                  // longest FFT that fits into the internal snapshot
    static constexpr int MAX_SAMPLES = XBLOCKS * XBLOCK / iq::WORD;
    // Buffer of the current configuration
    uint8_t* raw = nullptr;
    int blocks = 0, blockSize = 0;
    int bytes() const { return blocks * blockSize; }
    bool ext() const { return raw == rawExt; }

    // Finding the word boundary costs up to one word; two more as reserve for a lost clock
    bool select(int fft) {
        const bool big = fft > SHORT_N;
        raw = big ? rawExt : rawInt;
        blockSize = big ? XBLOCK : BLOCK;
        blocks = big ? ((fft + 3) * iq::WORD + XBLOCK - 1) / XBLOCK : BLOCKS;
        gdma_transfer_config_t t = {};
        t.max_data_burst_size = big ? 32 : 0;
        t.access_ext_mem = big;
        return gdma_config_transfer(ch, &t) == ESP_OK;
    }

    Hw(Cc1101Radio& r, int g2) : radio(r), gdo2(g2), miso(r.miso()) {}

    bool alloc() {
        desc = (dma_descriptor_t*)heap_caps_aligned_calloc(4, XBLOCKS, sizeof(dma_descriptor_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        rawInt = (uint8_t*)heap_caps_aligned_alloc(4, BLOCKS * BLOCK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        rawExt = (uint8_t*)heap_caps_aligned_alloc(64, XBLOCKS * XBLOCK, MALLOC_CAP_SPIRAM);
        row = (uint8_t*)heap_caps_malloc(ROW_MAX, MALLOC_CAP_SPIRAM);
        work = (float*)heap_caps_malloc(2 * SHORT_N * sizeof(float), MALLOC_CAP_INTERNAL);
        workExt = (float*)heap_caps_malloc(2 * iq::Spectrum::MAX_N * sizeof(float), MALLOC_CAP_SPIRAM);
        samples = (int16_t*)heap_caps_malloc(2 * MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        tables = (float*)heap_caps_malloc(4 * iq::Spectrum::MAX_N * sizeof(float), MALLOC_CAP_SPIRAM);
        if (!desc || !rawInt || !rawExt || !row || !work || !workExt || !samples || !tables) return false;
        gdma_channel_alloc_config_t c = {};
        c.direction = GDMA_CHANNEL_DIRECTION_RX;
        if (gdma_new_ahb_channel(&c, &ch) != ESP_OK) { ch = nullptr; return false; }
        if (gdma_connect(ch, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_CAM, 0)) != ESP_OK) return false;
        gdma_strategy_config_t st = {};
        st.owner_check = true;
        if (gdma_apply_strategy(ch, &st) != ESP_OK) return false;
        periph_module_enable(PERIPH_LCD_CAM_MODULE);
        periph_module_reset(PERIPH_LCD_CAM_MODULE);
        camOn = true;
        return true;
    }
    Hw(const Hw&) = delete;
    ~Hw() {
        if (ch) { gdma_stop(ch); gdma_disconnect(ch); gdma_del_channel(ch); }
        if (camOn) periph_module_disable(PERIPH_LCD_CAM_MODULE);
        for (int g : {radio.gdo0(), gdo2, miso}) { GPIO.pin[g].sync1_bypass = 0; GPIO.pin[g].sync2_bypass = 0; }
        for (void* p : {(void*)desc, (void*)rawInt, (void*)rawExt, (void*)row, (void*)work, (void*)workExt, (void*)samples, (void*)tables}) heap_caps_free(p);
    }

    bool waitState(uint8_t want) {
        for (int i = 0; i < 20; i++) {
            const uint8_t a = radio.status(0x35) & 0x1F, b = radio.status(0x35) & 0x1F;
            if (a == want && b == want) return true;
            vTaskDelay(1);
        }
        return false;
    }
    // The edges of I and Q disturb SPI: GDO2 goes off first, and is confirmed twice
    bool outputsOff() {
        bool ok = false;
        for (int i = 0; i < 50 && !ok; i++) {
            radio.writeReg(0x00, GDO_OFF);
            ok = radio.readReg(0x00) == GDO_OFF && radio.readReg(0x00) == GDO_OFF;
        }
        for (uint8_t r : {0x01, 0x02}) ok = radio.setReg(r, GDO_OFF) && ok;
        outputs = !ok;
        return ok;
    }
    bool outputsOn() {
        for (int i = 0; i < 20; i++) {
            radio.writeReg(0x00, GDO_OFF); radio.writeReg(0x01, GDO_CLOCK); radio.writeReg(0x02, GDO_IQ);
            if (radio.readReg(0x00) == GDO_OFF && radio.readReg(0x01) == GDO_CLOCK && radio.readReg(0x02) == GDO_IQ) {
                radio.writeReg(0x00, GDO_IQ);      // last access: from here on no SPI
                outputs = true;
                delayMicroseconds(500);
                return true;
            }
        }
        return false;
    }
    bool setup() {
        radio.strobe(0x36);                        // SIDLE
        if (!waitState(0x01)) return false;
        for (const auto& r : kRegs) {
            bool ok = false;
            for (int i = 0; i < 3 && !ok; i++) { radio.writeReg(r[0], r[1]); ok = radio.readReg(r[0]) == r[1]; }
            if (!ok) return false;
        }
        return true;
    }
    bool tune(const Config& c, const iq::Span& s) {
        if (outputs && !outputsOff()) return false;
        radio.strobe(0x36);
        if (!waitState(0x01)) return false;
        const uint32_t f = iq::freqWord(c.freqMHz);
        const uint8_t v[4][2] = {{0x0D, (uint8_t)(f >> 16)}, {0x0E, (uint8_t)(f >> 8)}, {0x0F, (uint8_t)f}, {0x10, s.mdmcfg4}};
        for (const auto& r : v) {
            bool ok = false;
            for (int i = 0; i < 3 && !ok; i++) { radio.writeReg(r[0], r[1]); ok = radio.readReg(r[0]) == r[1]; }
            if (!ok) return false;
        }
        radio.strobe(0x34);                        // SRX, calibrates on the way
        return waitState(0x0D) && outputsOn();
    }

    bool start(bool is868) {
        // PSRAM: the cache must neither write old lines back into the snapshot nor serve them later
        if (ext() && esp_cache_msync(raw, bytes(), ESP_CACHE_MSYNC_FLAG_DIR_M2C) != ESP_OK) return false;
        for (int i = 0; i < blocks; i++) {
            desc[i].dw0.length = 0; desc[i].dw0.suc_eof = 0; desc[i].dw0.err_eof = 0;
            desc[i].dw0.size = blockSize;
            desc[i].dw0.owner = 1;
            desc[i].buffer = raw + i * blockSize;
            desc[i].next = i + 1 < blocks ? &desc[i + 1] : nullptr;
        }
        const int sync = is868 ? 1 : 2;            // synchroniser setting found per module by measurement
        for (int g : {radio.gdo0(), gdo2, miso}) { GPIO.pin[g].sync1_bypass = sync; GPIO.pin[g].sync2_bypass = sync; }
        esp_rom_gpio_connect_in_signal(radio.gdo0(), CAM_DATA_IN0_IDX, false);
        esp_rom_gpio_connect_in_signal(gdo2, CAM_DATA_IN1_IDX, false);
        for (int i = 2; i < 8; i++) esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ZERO_INPUT, CAM_DATA_IN0_IDX + i, false);
        esp_rom_gpio_connect_in_signal(miso, CAM_PCLK_IDX, false);
        esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, CAM_H_ENABLE_IDX, false);
        esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, CAM_H_SYNC_IDX, false);
        esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ZERO_INPUT, CAM_V_SYNC_IDX, false);
        LCD_CAM.cam_ctrl.val = 0;
        LCD_CAM.cam_ctrl.cam_clk_sel = 3;          // 160 MHz / 2
        LCD_CAM.cam_ctrl.cam_clkm_div_num = 2;
        LCD_CAM.cam_ctrl1.val = 0;
        // This 16 bit counter closes a descriptor when it ends: let it end on a descriptor boundary
        LCD_CAM.cam_ctrl1.cam_rec_data_bytelen = ext() ? 65536 / XBLOCK * XBLOCK - 1 : 65535;
        LCD_CAM.cam_ctrl1.cam_reset = 1; LCD_CAM.cam_ctrl1.cam_reset = 0;
        LCD_CAM.cam_ctrl1.cam_afifo_reset = 1; LCD_CAM.cam_ctrl1.cam_afifo_reset = 0;
        const bool started = gdma_start(ch, (intptr_t)desc) == ESP_OK;
        LCD_CAM.cam_ctrl.cam_update = 1;
        LCD_CAM.cam_ctrl1.cam_start = 1;
        for (int i = 0; i < 3; i++) {              // the port wants clean VSYNC edges while the clock runs
            delayMicroseconds(5);
            esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, CAM_V_SYNC_IDX, false);
            if (i == 2) break;
            delayMicroseconds(5);
            esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ZERO_INPUT, CAM_V_SYNC_IDX, false);
        }
        return started;
    }
    void stop() {
        LCD_CAM.cam_ctrl1.cam_start = 0;
        LCD_CAM.cam_ctrl.cam_update = 1;
        gdma_stop(ch);
        gdma_reset(ch);
    }
    // One gapless snapshot; false = no clock (timeout)
    bool snapshot(bool is868, float rateKHz) {
        if (!start(is868)) { stop(); vTaskDelay(pdMS_TO_TICKS(10)); return false; }
        vTaskDelay(pdMS_TO_TICKS((uint32_t)(bytes() / iq::WORD / rateKHz)) + 1);
        const uint32_t t0 = millis();
        volatile dma_descriptor_t& last = desc[blocks - 1];
        while (last.dw0.owner && millis() - t0 < 20) vTaskDelay(1);
        stop();
        for (int i = 0; i < blocks; i++) {         // only complete pieces: decode() relies on gapless clocks
            volatile dma_descriptor_t& d = desc[i];
            if (d.dw0.owner || d.dw0.err_eof || d.dw0.length != blockSize) return false;
        }
        return !ext() || esp_cache_msync(raw, bytes(), ESP_CACHE_MSYNC_FLAG_DIR_M2C) == ESP_OK;
    }
};

void IqSpectrum::begin(int g433, int g868) {
    gdo2_[0] = g433;
    gdo2_[1] = g868;
    mtx_ = xSemaphoreCreateMutexStatic(&mtxMem_);
    for (int g : gdo2_) if (g >= 0) pinMode(g, INPUT);
}

const char* IqSpectrum::check(const Config& c) {
    if (!iq::validFreq(c.is868, c.freqMHz)) return c.is868 ? "Frequenz außerhalb 779–928 MHz" : "Frequenz außerhalb 387–464 MHz";
    if (!iq::findSpan(c.is868, c.spanKHz)) return "Spanne auf diesem Modul nicht möglich";
    if (!iq::validFft(c.fft)) return "FFT muss 256, 512, 1024, 2048 oder 4096 sein";
    if (!iq::validRows(c.rowsPerS)) return "Zeilen je Sekunde: 5, 10 oder 20";
    return nullptr;
}

int IqSpectrum::wanted(uint32_t* gen) const {
    Guard g(mtx_);
    if (gen) *gen = gen_;
    return want_ ? (cfg_.is868 ? 1 : 0) : -1;
}

void IqSpectrum::request(const Config& c) {
    Guard g(mtx_);
    cfg_ = c;
    cfg_.spanKHz = iq::findSpan(c.is868, c.spanKHz)->rateKHz;
    gen_++;
    first_ = head_;
    error_[0] = 0;
    lost_ = 0;
    coverage_ = 0;
    leaseMs_ = millis();                          // a loan without readable data ends after 3 s anyway, see loop()
    state_ = State::Starting;
    want_ = true;
}

void IqSpectrum::requestStop() {
    Guard g(mtx_);
    want_ = false;
    state_ = State::Off;
}

void IqSpectrum::fail(uint32_t gen, const char* text) {
    Guard g(mtx_);
    if (gen != gen_ || !want_) return;
    strlcpy(error_, text, sizeof error_);
    want_ = false;
    state_ = State::Error;
    Serial.printf("[RF] Spektrum: %s\n", text);
}

bool IqSpectrum::leaseOver() {
    Guard g(mtx_);
    if (!want_ || millis() - leaseMs_ <= LEASE_MS) return false;
    want_ = false;
    state_ = State::Off;
    return true;
}

String IqSpectrum::statusJson() const {
    static const char* const kState[] = {"off", "starting", "running", "error"};
    JsonDocument doc;
    Config c;
    {
        Guard g(mtx_);
        c = cfg_;
        doc["state"] = kState[(int)state_];
        doc["error"] = String(error_);
        doc["coverage"] = coverage_;
        doc["lost"] = lost_;
        doc["gen"] = gen_;
    }
    doc["band"] = c.is868 ? "868" : "433";
    doc["freqMHz"] = c.freqMHz;
    doc["spanKHz"] = c.spanKHz;
    doc["fft"] = c.fft;
    doc["rowsPerS"] = c.rowsPerS;
    for (int m = 0; m < 2; m++) {
        JsonObject b = doc["bands"][m ? "868" : "433"].to<JsonObject>();
        b["available"] = available(m);
        b["minMHz"] = m ? 779 : 387;
        b["maxMHz"] = m ? 928 : 464;
        int n;
        const iq::Span* s = iq::spans(m, n);
        JsonArray a = b["spansKHz"].to<JsonArray>();
        for (int i = 0; i < n; i++) a.add(s[i].rateKHz);
    }
    String out;
    serializeJson(doc, out);
    return out;
}

size_t IqSpectrum::read(uint32_t since, uint8_t* out, size_t cap) {
    if (!out || cap < HEADER) return 0;
    Guard g(mtx_);
    leaseMs_ = millis();
    const size_t row = 4 + 2 * cfg_.fft;
    const uint32_t oldest = head_ - std::min<uint32_t>(head_ - first_, ROWS);
    uint32_t from = since - oldest <= head_ - oldest ? since : oldest;      // also right after a wrap or an unknown seq
    uint32_t n = std::min<uint32_t>(head_ - from, (cap - HEADER) / row);
    if (!rows_) n = 0;
    memset(out, 0, HEADER);
    memcpy(out, "LSP1", 4);
    put16(out + 4, cfg_.fft);
    put16(out + 6, n);
    put32(out + 8, from);
    put32(out + 12, gen_);
    put32(out + 16, (uint32_t)lround(cfg_.freqMHz * 1e6));
    put32(out + 20, (uint32_t)lroundf(cfg_.spanKHz * 1000));
    put16(out + 24, 1000 / cfg_.rowsPerS);
    out[26] = (uint8_t)state_;
    out[27] = (uint8_t)lroundf(std::min(coverage_, 1.0f) * 100);
    put32(out + 28, from + n);
    for (uint32_t i = 0; i < n; i++) memcpy(out + HEADER + i * row, rows_ + (from + i) % ROWS * ROW_MAX, row);
    return HEADER + n * row;
}

bool IqSpectrum::start(int m, uint32_t gen, Cc1101Radio& radio) {
    if (gdo2_[m] < 0) { fail(gen, "GDO2 ist nicht angeschlossen"); return false; }
    if (!rows_) {                                  // allocated once, kept
        uint8_t* p = (uint8_t*)heap_caps_malloc(ROWS * ROW_MAX, MALLOC_CAP_SPIRAM);
        Guard g(mtx_);
        rows_ = p;
    }
    if (!rows_) { fail(gen, "Zu wenig Speicher"); return false; }
    radio_ = &radio;
    startGen_ = gen;
    done_ = false;
    owned_ = m;
    if (xTaskCreatePinnedToCore(taskFunc, "iqSpec", 4096, this, 2, nullptr, 0) == pdPASS) return true;
    owned_ = -1;
    fail(gen, "Zu wenig Speicher");
    return false;
}

void IqSpectrum::taskFunc(void* arg) {
    ((IqSpectrum*)arg)->run();
    ((IqSpectrum*)arg)->done_ = true;             // the scheduler now restores the receive profile
    vTaskDelete(nullptr);
}

void IqSpectrum::run() {
    Cc1101Radio::Lock lock(*radio_);
    Hw hw(*radio_, gdo2_[owned_]);
    if (!hw.alloc()) { fail(startGen_, "Zu wenig interner Speicher"); return; }
    radio_->saveRegs();
    if (hw.setup()) loop(hw);
    else fail(startGen_, "Funkmodul antwortet nicht richtig");
    // Give the module back exactly as it was; a chip reset helps if SPI stays disturbed
    for (int i = 0; i < 4; i++) {
        const bool off = hw.outputsOff();
        if (!off) Serial.println("[RF] Spektrum: Testausgänge nicht bestätigt aus");
        radio_->strobe(0x36);                              // SIDLE
        if (off && hw.waitState(0x01) && radio_->restoreRegsVerified()) return;
        Serial.printf("[RF] Spektrum: Rückgabe des Moduls %s, Versuch %d fehlgeschlagen\n", radio_->name(), i + 1);
        radio_->strobe(0x30);                              // SRES
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    radio_->restoreRegs();                                 // last resort; the scheduler writes its profile anyway
}

void IqSpectrum::loop(Hw& hw) {
    const bool is868 = owned_ == 1;
    uint8_t* const row = hw.row;
    iq::Spectrum sp;
    Config c;
    const iq::Span* span = nullptr;
    uint32_t gen = 0, rowMs = 0, used = 0, lost = 0;
    uint32_t goodMs = millis();                            // last readable snapshot, not reset by retuning
    int bad = 0;
    for (;;) {
        if (leaseOver()) { Serial.println("[RF] Spektrum: keine Abfrage mehr"); return; }
        bool changed = false;
        {
            Guard g(mtx_);
            if (!want_ || cfg_.is868 != is868) return;     // stopped or other module: the scheduler goes on
            if (gen_ != gen) { gen = gen_; c = cfg_; changed = true; }
        }
        if (changed) {
            span = iq::findSpan(is868, c.spanKHz);
            if (!hw.tune(c, *span)) { fail(gen, "Funkmodul lässt sich nicht einstellen"); return; }
            if (!hw.select(c.fft)) { fail(gen, "Aufzeichnung lässt sich nicht einstellen"); return; }
            sp.begin(c.fft, c.fft > Hw::SHORT_N ? hw.workExt : hw.work, hw.tables);
            rowMs = millis();
            used = lost = 0;
            bad = 0;
        }
        int n = 0;
        if (hw.snapshot(is868, span->rateKHz)) {
            iq::DecodeStats st;
            n = iq::decode(hw.raw, hw.bytes(), hw.samples, Hw::MAX_SAMPLES, st);
        }
        if (n < c.fft) {                                   // clock or word boundary missing
            lost++;
            if (millis() - goodMs > 3000) { fail(gen, "Kein lesbarer Datenstrom vom Funkmodul"); return; }
            if (++bad % 8 == 0 && !hw.tune(c, *span)) { fail(gen, "Funkmodul lässt sich nicht einstellen"); return; }
        } else {
            goodMs = millis();
            bad = 0;
            sp.add(hw.samples, n);
            used += n / c.fft * c.fft;
        }
        const uint32_t dt = millis() - rowMs, want = 1000 / c.rowsPerS;
        if (dt < want || !sp.blocks()) continue;
        put32(row, millis());
        sp.finish(row + 4, row + 4 + c.fft);
        {
            Guard g(mtx_);
            if (gen == gen_ && want_) {                    // else: not this configuration any more
                memcpy(rows_ + head_ % ROWS * ROW_MAX, row, 4 + 2 * c.fft);
                head_++;
                coverage_ = used / (span->rateKHz * dt);
                lost_ = lost;
                state_ = State::Running;
            }
        }
        rowMs = dt < 2 * want ? rowMs + want : millis();
        used = 0;
    }
}
