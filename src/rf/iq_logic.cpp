#include "iq_logic.h"

#include <cmath>
#include <cstring>

namespace iq {

// 26 MHz / (8 * (4 + M) * 2^E) is the filter bandwidth, the sample rate is twice that.
// The 868 module gives no readable clock at 232 kHz and below (night series 2026-12-15).
static const Span k433[] = {{0xD7, 162.5f}, {0xC7, 203.125f}, {0xB7, 232.143f}, {0xA7, 270.833f}, {0x97, 325.0f}, {0x87, 406.25f}};
static const Span k868[] = {{0x87, 406.25f}, {0x67, 541.667f}, {0x57, 650.0f}};

const Span* spans(bool is868, int& count) {
    count = is868 ? sizeof k868 / sizeof *k868 : sizeof k433 / sizeof *k433;
    return is868 ? k868 : k433;
}

const Span* findSpan(bool is868, float s) {
    int n;
    const Span* t = spans(is868, n);
    for (int i = 0; i < n; i++)
        if (std::fabs(t[i].rateKHz - s) < 1.0f) return t + i;
    return nullptr;
}

bool validFreq(bool is868, double f) { return is868 ? f >= 779 && f <= 928 : f >= 387 && f <= 464; }
bool validFft(int n) { return n == 256 || n == 512 || n == 1024 || n == 2048 || n == 4096; }
bool validRows(int r) { return r == 5 || r == 10 || r == 20; }
uint32_t freqWord(double mhz) { return (uint32_t)std::lround(mhz * 65536.0 / 26.0); }

// Bits 0, 1, 16 and 21 of a word are fixed; the one in bit 21 exists only in Q.
static inline bool wordOk(const uint8_t* b) {
    return ((b[0] | b[1]) & 3) == 0 && ((b[16] | b[21]) & 1) == 0 && (b[21] & 2);
}

int decode(const uint8_t* raw, size_t n, int16_t* out, int maxSamples, DecodeStats& st) {
    const int need = 40;
    if (n < (size_t)(need + 1) * WORD) return 0;
    int p = 0;
    for (; p < WORD; p++) {
        int k = 0;
        while (k < need && wordOk(raw + p + k * WORD)) k++;
        if (k == need) break;
    }
    if (p == WORD) return 0;
    int got = 0, badRun = 0, pI = 0, pQ = 0;
    size_t o = p;
    while (got < maxSamples && o + WORD <= n) {
        const uint8_t* b = raw + o;
        if (!wordOk(b)) {
            // a clock was lost or doubled in the previous word: realign by up to two clocks
            static const int8_t SH[] = {-1, 1, -2, 2};
            for (int sh : SH)
                if (o >= 2 && o + sh + 3 * WORD <= n && wordOk(b + sh) && wordOk(b + sh + WORD) && wordOk(b + sh + 2 * WORD)) {
                    o += sh;
                    b += sh;
                    st.slips++;
                    break;
                }
        }
        if (wordOk(b)) badRun = 0;
        else { st.bad++; if (++badRun > 20) return 0; }   // boundary lost: a gap is better than garbage
        int I = 0, Q = 0;
        for (int k = 2; k < 11; k++) { I = I << 1 | (b[k] & 1); Q = Q << 1 | (b[k] >> 1 & 1); }
        // The sign bit is the first edge after the pause and may arrive late (1 read as 0).
        // 0111.. is then ambiguous; the previous sample decides.
        if (I >> 5 == 7 && pI < 64) I |= 256;
        if (Q >> 5 == 7 && pQ < 64) Q |= 256;
        if (I > 255) I -= 512;
        if (Q > 255) Q -= 512;
        pI = I;
        pQ = Q;
        *out++ = (int16_t)I;
        *out++ = (int16_t)Q;
        got++;
        o += WORD;
    }
    return got;
}

void Spectrum::begin(int n, float* work, float* t) {
    n_ = n;
    work_ = work; tw_ = t; win_ = t + n; sum_ = t + 2 * n; max_ = t + 3 * n;
    for (int i = 0; i < n / 2; i++) {
        const double a = -2 * M_PI * i / n;
        tw_[2 * i] = (float)std::cos(a);
        tw_[2 * i + 1] = (float)std::sin(a);
    }
    for (int i = 0; i < n; i++) win_[i] = (float)(0.5 - 0.5 * std::cos(2 * M_PI * i / n));
    std::memset(sum_, 0, n * 2 * sizeof(float));
    blocks_ = 0;
    dcInit_ = false;
}

// radix 2, decimation in time, in place
void Spectrum::fft() {
    float* x = work_;
    for (int i = 1, j = 0; i < n_; i++) {
        int bit = n_ >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = x[2 * i]; x[2 * i] = x[2 * j]; x[2 * j] = t;
            t = x[2 * i + 1]; x[2 * i + 1] = x[2 * j + 1]; x[2 * j + 1] = t;
        }
    }
    for (int len = 2; len <= n_; len <<= 1) {
        const int half = len / 2, step = n_ / len;
        for (int i = 0; i < n_; i += len)
            for (int k = 0; k < half; k++) {
                const float wr = tw_[2 * k * step], wi = tw_[2 * k * step + 1];
                float* a = x + 2 * (i + k);
                float* b = a + len;
                const float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr; b[1] = a[1] - ti;
                a[0] += tr; a[1] += ti;
            }
    }
}

void Spectrum::add(const int16_t* iq, int samples) {
    if (!n_ || samples < n_) return;
    float mi = 0, mq = 0;
    for (int i = 0; i < samples; i++) { mi += iq[2 * i]; mq += iq[2 * i + 1]; }
    mi /= samples;
    mq /= samples;
    // slow tracker: removes the fixed offset of the converter, not a carrier in the centre of one block
    if (!dcInit_) { dcI_ = mi; dcQ_ = mq; dcInit_ = true; }
    else { dcI_ += (mi - dcI_) / 64; dcQ_ += (mq - dcQ_) / 64; }
    for (int s = 0; s + n_ <= samples; s += n_) {
        const int16_t* p = iq + 2 * s;
        for (int i = 0; i < n_; i++) {
            work_[2 * i] = (p[2 * i] - dcI_) * win_[i];
            work_[2 * i + 1] = (p[2 * i + 1] - dcQ_) * win_[i];
        }
        fft();
        for (int i = 0; i < n_; i++) {
            const float* c = work_ + 2 * ((i + n_ / 2) & (n_ - 1));
            const float pw = c[0] * c[0] + c[1] * c[1];
            sum_[i] += pw;
            if (pw > max_[i]) max_[i] = pw;
        }
        blocks_++;
    }
}

void Spectrum::finish(uint8_t* mean, uint8_t* peak) {
    const float ref = FULL_SCALE * n_ / 2;          // full scale tone with Hann window
    const float k = 1.0f / (ref * ref);
    auto code = [](float pw) {
        const float v = (10 * std::log10(pw + 1e-13f) + 120) * 2;
        return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
    };
    const float m = blocks_ ? k / blocks_ : 0;
    for (int i = 0; i < n_; i++) { mean[i] = code(sum_[i] * m); peak[i] = code(max_[i] * k); }
    std::memset(sum_, 0, n_ * 2 * sizeof(float));
    blocks_ = 0;
}

}  // namespace iq
