// Host test of the I/Q spectrum logic (synthetic words only)
#include "../src/rf/iq_logic.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

static void word(std::vector<uint8_t>& v, int I, int Q) {
    uint8_t w[23] = {};
    for (int k = 0; k < 9; k++) w[2 + k] = (I >> (8 - k) & 1) | (Q >> (8 - k) & 1) << 1;
    for (int k = 11; k < 16; k++) w[k] = k & 1 ? 3 : 0;     // low bits, not used
    w[21] = 2;
    v.insert(v.end(), w, w + 23);
}

int main() {
    // round trip, unknown word boundary
    for (int lead = 0; lead < 23; lead++) {
        std::vector<uint8_t> raw(lead, 1);
        std::vector<int> want;
        for (int i = 0; i < 300; i++) {
            const int I = (int)std::lround(100 * std::sin(i * .07)), Q = (int)std::lround(100 * std::cos(i * .07));
            word(raw, I, Q);
            want.push_back(I); want.push_back(Q);
        }
        std::vector<int16_t> out(600);
        iq::DecodeStats st;
        const int n = iq::decode(raw.data(), raw.size(), out.data(), 300, st);
        assert(n >= 299 && st.bad == 0);
        const int skip = 300 - n;
        for (int i = 0; i < n * 2; i++) assert(out[i] == want[i + 2 * skip]);
    }
    // a lost clock: realigned within a few words; noise: rejected; short input: rejected
    {
        std::vector<uint8_t> raw;
        for (int i = 0; i < 200; i++) word(raw, 20, -20);
        raw.erase(raw.begin() + 23 * 100 + 8);
        std::vector<int16_t> out(400);
        iq::DecodeStats st;
        assert(iq::decode(raw.data(), raw.size(), out.data(), 200, st) >= 198);
        assert(st.slips == 1 && st.bad <= 1);
        std::vector<uint8_t> noise(23 * 200);
        uint32_t r = 1;
        for (auto& b : noise) { r = r * 1103515245u + 12345u; b = r >> 16 & 3; }
        assert(iq::decode(noise.data(), noise.size(), out.data(), 200, st) == 0);
        assert(iq::decode(raw.data(), 100, out.data(), 200, st) == 0);
    }
    // a tone lands in the right bin with the right level, positive frequency = upper half
    for (int n : {256, 512, 1024, 2048, 4096}) {
        std::vector<float> work(2 * n), tab(4 * n);
        iq::Spectrum s;
        s.begin(n, work.data(), tab.data());
        for (int bin : {n / 8, -n / 4}) {
            std::vector<int16_t> x(2 * n * 2);
            for (int i = 0; i < 2 * n; i++) {
                const double a = 2 * M_PI * bin * i / n;
                x[2 * i] = (int16_t)std::lround(128 * std::cos(a));
                x[2 * i + 1] = (int16_t)std::lround(128 * std::sin(a));
            }
            s.resetDc();
            s.add(x.data(), 2 * n);
            assert(s.blocks() == 2);
            std::vector<uint8_t> mean(n), peak(n);
            s.finish(mean.data(), peak.data());
            assert(s.blocks() == 0);
            int best = 0;
            for (int i = 0; i < n; i++) if (mean[i] > mean[best]) best = i;
            assert(best == n / 2 + bin);
            assert(std::fabs(mean[best] / 2.0 - 120 + 6.02) < .6 && peak[best] >= mean[best] - 1);
            assert(mean[(best + n / 3) % n] < 120);          // far away: below -60 dBFS
        }
    }
    // parameters
    int c;
    iq::spans(false, c); assert(c == 6);
    iq::spans(true, c); assert(c == 3);
    assert(iq::findSpan(false, 406.25f)->mdmcfg4 == 0x87 && !iq::findSpan(true, 232.143f) && !iq::findSpan(false, 0));
    assert(iq::validFreq(false, 433.92f) && !iq::validFreq(false, 868) && iq::validFreq(true, 868.95f) && !iq::validFreq(true, NAN));
    assert(iq::validFft(512) && iq::validFft(4096) && !iq::validFft(8192) && !iq::validFft(1000) && iq::validRows(10) && !iq::validRows(0));
    assert(iq::freqWord(433.92f) == 0x10B071 || iq::freqWord(433.92f) == 0x10B072);
    puts("iq_logic_test: ok");
}
