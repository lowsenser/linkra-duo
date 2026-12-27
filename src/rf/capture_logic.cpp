#include "capture_logic.h"

namespace capture {

CaptureParams paramsFor(const RxProfile& p) {
    CaptureParams c;
    c.ook = p.mod == RxMod::OOK;
    c.minPulseUs = p.minPulseUs ? p.minPulseUs : (c.ook ? 50 : 30);
    c.foldHighUs = p.foldHighUs != 0xFFFF ? p.foldHighUs : (c.ook ? 150 : 0);
    c.idleUs = p.idleUs ? p.idleUs : (c.ook ? 10000 : 3000);
    c.levelGate = p.levelGate;
    c.minPairs = c.ook ? 17 : 10;
    c.squelchHigh = p.squelchHigh;
    c.squelchMax = p.squelchMax;
    c.squelchSlot = p.squelchSlot < Squelch::kSlots ? p.squelchSlot : 0;
    return c;
}

unsigned buildTrain(uint8_t* lv, uint32_t* du, unsigned m, const CaptureParams& cp, int* pulse, int* gap,
                    unsigned maxPairs, uint32_t trailingGapUs, uint32_t& totalUs) {
    // Carrier spikes in the gaps become gap time – OOK only and only isolated ones (both
    // neighbouring gaps at least 2x longer). Protocols with short pulses (Schrader TPMS
    // 120 us, HCS361 100 us) have pulse-length gaps and stay intact (review 02 B2/B3).
    if (cp.ook && cp.foldHighUs) {
        for (unsigned i = 1; i + 1 < m; i++) {
            if (lv[i] && du[i] < cp.foldHighUs && !lv[i - 1] && !lv[i + 1] && du[i - 1] >= 2 * du[i] &&
                du[i + 1] >= 2 * du[i])
                lv[i] = 0;
        }
    }
    // merge equal neighbours; in the first pass also fold glitches into the previous segment
    for (int pass = 0; pass < 2; pass++) {
        unsigned k = 0;
        for (unsigned i = 0; i < m; i++) {
            if (k && (lv[k - 1] == lv[i] || (pass == 0 && du[i] < cp.minPulseUs))) { du[k - 1] += du[i]; continue; }
            lv[k] = lv[i];
            du[k++] = du[i];
        }
        m = k;
    }
    unsigned n = 0, i = 0;
    totalUs = 0;
    while (i < m && lv[i] == 0) i++;   // a train starts with a pulse
    bool open = false;
    for (; i < m && n < maxPairs; i++) {
        totalUs += du[i];
        if (lv[i]) { pulse[n] = (int)du[i]; open = true; }
        else { gap[n++] = (int)du[i]; open = false; }
    }
    if (open && n < maxPairs) gap[n++] = (int)trailingGapUs;
    return n;
}

bool NoiseTracker::sample(int rssi, bool receiving) {
    if (!receiving || !boot_) { sum_ += rssi; n_++; }
    if (n_ <= kSamples) return false;
    average_ = (int)(sum_ / n_);
    threshold_ = average_ + delta_;
    boot_ = true;
    sum_ = 0;
    n_ = 0;
    return true;
}

int Squelch::update(uint32_t n, uint32_t now) {
    if (n > high_) {
        set(db_ + 2);
        lastRaiseMs_ = now;
        raised_ = true;
    } else if (n <= kLow && db_ > 0 && (!raised_ || now - lastRaiseMs_ >= kHoldMs) && now - lastLowerMs_ >= kLowerMs) {
        db_--;
        lastLowerMs_ = now;
    }
    return db_;
}

CarrierFramer::Event CarrierFramer::tick(uint32_t nowUs, int rssi, int threshold, const CaptureParams& cp) {
    if (rssi > threshold) {
        if (!active_) {
            active_ = true;
            start_ = nowUs;
            peak_ = rssi;
            end_ = nowUs;
            return Event::Start;
        }
        if (rssi > peak_) peak_ = rssi;
        end_ = nowUs;
        if (end_ - start_ > cp.maxUs) { active_ = false; return Event::Abort; }
        return Event::None;
    }
    if (active_ && nowUs - end_ >= cp.endHoldUs) { active_ = false; return Event::End; }
    return Event::None;
}

}  // namespace capture
