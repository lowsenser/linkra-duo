#pragma once
// I/Q spectrum, hardware independent part (host test: tests/iq_logic_test.cpp).
//
// With IOCFG2 = IOCFG0 = 0x11 the CC1101 puts its channel filter output on the pins:
// GDO1 is the bit clock, GDO0 carries I and GDO2 carries Q, 23 clocks per sample at
// twice the filter bandwidth. Undocumented, found by measurement (2026-12-15).
// One captured byte is one clock: bit 0 = I, bit 1 = Q.
#include <cstddef>
#include <cstdint>

namespace iq {

constexpr int WORD = 23;          // clocks per I/Q sample
constexpr float FULL_SCALE = 256; // samples are 9 bit two's complement

struct Span { uint8_t mdmcfg4; float rateKHz; };   // channel filter setting and resulting sample rate

const Span* spans(bool is868, int& count);         // settings that deliver clean words on this module
const Span* findSpan(bool is868, float spanKHz);   // nullptr if not offered
bool validFreq(bool is868, double mhz);
bool validFft(int n);                              // 256 to 4096, powers of two
bool validRows(int perSecond);                     // 5, 10, 20
uint32_t freqWord(double mhz);                      // FREQ2..0 for the 26 MHz crystal

struct DecodeStats { uint32_t bad = 0, slips = 0; };
// Raw clocks -> interleaved I,Q. Returns the number of samples (0 = no word boundary found).
int decode(const uint8_t* raw, size_t n, int16_t* out, int maxSamples, DecodeStats& st);

// Hann windowed FFT with mean and peak power per bin, lowest frequency first
class Spectrum {
public:
    static constexpr int MAX_N = 4096;
    // work: 2 * n floats (fast memory); tables: 4 * n floats (twiddles, window, accumulators)
    void begin(int n, float* work, float* tables);
    void resetDc() { dcInit_ = false; }
    void add(const int16_t* iq, int samples);      // every complete block of n samples
    int blocks() const { return blocks_; }
    // dBFS = code / 2 - 120; clears the accumulators
    void finish(uint8_t* mean, uint8_t* peak);

private:
    void fft();
    int n_ = 0, blocks_ = 0;
    float *work_ = nullptr, *tw_ = nullptr, *win_ = nullptr, *sum_ = nullptr, *max_ = nullptr;
    float dcI_ = 0, dcQ_ = 0;
    bool dcInit_ = false;
};

}  // namespace iq
