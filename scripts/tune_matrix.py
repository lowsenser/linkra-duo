#!/usr/bin/env python3
"""A/B tuning of the CC1101 receive settings on a running Linkra Duo.

Each variant is applied to the tuning slot (tune433 / tune868) via
POST /api/rf/tune and held for --seconds. Variants are interleaved with the
baseline (A B A C A D ...) so slow changes in the RF environment average out.
Decoded events are read from the SSE stream and attributed to the variant that
was active when they arrived.

usage:
  python3 scripts/tune_matrix.py --band 868 --seconds 60 [--host HOST] [--rounds 1]
--host defaults to $LINKRA_HOST, else linkra-duo.local. Logs in once (user,
password, 2FA prompted, never stored).
Prints, per variant, decodes per reference device, median RSSI and SNR.
"""
import argparse, json, os, statistics, sys, threading, time, urllib.request
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import linkra_client as lc

BASE_868 = dict(band="868", mod="FSK", freqMHz=868.35, bwKHz=270, bitrateKbps=17.24, devKHz=40,
                agc2=0x07, agc1=0x00, agc0=0x91, frend1=0xB6, fsctrl1=0x06,
                squelchHigh=6, squelchMax=12, squelchSlot=1)   # noise squelch: firmware default
VARIANTS_868 = [
    # noise squelch (since 0.8.2): higher limit / low cap; each variant keeps its own learned value
    ("sqHigh20",     dict(squelchHigh=20, squelchSlot=2)),
    ("sqMax3",       dict(squelchMax=3, squelchSlot=3)),
    ("bw203",        dict(bwKHz=203)),
    ("bw325",        dict(bwKHz=325)),
    ("f868.30",      dict(freqMHz=868.30)),
    ("f868.40",      dict(freqMHz=868.40)),
    ("agcTI",        dict(agc2=0x43, agc1=0x40, agc0=0x91)),   # TI SmartRF 2-FSK recommendation
    ("agcUpstream",  dict(agc2=0xC7, agc1=0x40, agc0=0x93)),
    ("br38",         dict(bitrateKbps=38.4, minPulseUs=15)),
    ("dev50",        dict(devKHz=50)),
]
BASE_433 = dict(band="433", mod="OOK", freqMHz=433.92, bwKHz=162, bitrateKbps=3.79, devKHz=0, minPulseUs=0,
                agc2=0xC7, agc1=0x40, agc0=0x92, frend1=0xB6, fsctrl1=0x06)
VARIANTS_433 = [
    ("bw203",        dict(bwKHz=203)),
    ("old203-16dB",  dict(bwKHz=203, agc0=0x93)),   # home profile up to 0.8.0
    ("bw102",        dict(bwKHz=102)),
    ("bw58",         dict(bwKHz=58)),
    ("bw270",        dict(bwKHz=270)),
    ("bw325",        dict(bwKHz=325)),
    ("bw406",        dict(bwKHz=406)),
    ("f433.88",      dict(freqMHz=433.88)),
    ("f433.96",      dict(freqMHz=433.96)),
    ("agcFlipper",   dict(agc2=0x07, agc1=0x00, agc0=0x91)),
    ("agcMaxLna",    dict(agc2=0x03, agc1=0x00, agc0=0x91)),
    ("frend56",      dict(frend1=0x56)),
    ("tiOok",        dict(agc2=0x03, agc1=0x00, agc0=0x91, fsctrl1=0x08)),   # TI DN022 OOK
    ("c433.67-541",  dict(freqMHz=433.67, bwKHz=541)),   # covers 433.42 (Somfy) and 433.92
    ("c433.67-650",  dict(freqMHz=433.67, bwKHz=650)),
    # original configuration of the project start (433.67 MHz / 541 kHz, Flipper-style AGC)
    ("orig433",      dict(freqMHz=433.67, bwKHz=541, agc2=0x07, agc1=0x00, agc0=0x91)),
    # pulse capture (since 0.8.1): level gate soft/off, shorter idle end, no spike folding
    ("gateSoft",     dict(levelGate=1)),
    ("gateOff",      dict(levelGate=0)),
    ("old203-soft",  dict(bwKHz=203, agc0=0x93, levelGate=1)),
    ("idle6ms",      dict(idleUs=6000)),
    ("fold0",        dict(foldHighUs=0)),
]


def post(host, path, body):
    for attempt in range(4):   # the device may be busy for a moment (profile switch, flash write)
        try:
            return lc.req("POST", path, json.dumps(body).encode(), {"Content-Type": "application/json"}, timeout=8)
        except Exception:
            if attempt == 3:
                raise
            time.sleep(5)


class Collector(threading.Thread):
    """Decoded events from the SSE stream, stamped with the active window label."""
    def __init__(self, host):
        super().__init__(daemon=True)
        self.host, self.label, self.events, self.lock = host, None, [], threading.Lock()

    def run(self):
        while True:
            try:
                req = urllib.request.Request(f"http://{self.host}/api/events", headers={"Accept": "text/event-stream"})
                with lc.opener.open(req, timeout=30) as r:
                    for raw in r:
                        line = raw.decode("utf8", "replace").strip()
                        if not line.startswith("data: {") or '"decoded":true' not in line:
                            continue
                        try:
                            j = json.loads(line[6:])
                        except ValueError:
                            continue
                        with self.lock:
                            if self.label:
                                self.events.append((self.label, j))
            except Exception:
                time.sleep(1)

    def take(self):
        with self.lock:
            ev, self.events = self.events, []
        return ev


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default=None)
    ap.add_argument("--band", choices=["433", "868"], default="868")
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--only", nargs="*", help="subset of variant names")
    a = ap.parse_args()
    lc.set_host(a.host)
    a.host = lc.host
    lc.login()
    base, variants = (BASE_868, VARIANTS_868) if a.band == "868" else (BASE_433, VARIANTS_433)
    if a.only:
        variants = [v for v in variants if v[0] in a.only]
    params_of = dict(variants)
    tune_slot = "tune868" if a.band == "868" else "tune433"

    t_start = time.time()
    stamp = time.strftime("%Y-%m-%d_%H%M", time.localtime(t_start))
    root = Path(__file__).resolve().parent.parent
    summary_path = root / "docs" / "analysis" / f"tune_{a.band}_{stamp}.json"   # aggregated, no device ids
    raw_path = root / "build" / f"tune_{a.band}_{stamp}.jsonl"                    # per window, local only
    summary_path.parent.mkdir(parents=True, exist_ok=True)
    raw_path.parent.mkdir(parents=True, exist_ok=True)

    col = Collector(a.host); col.start(); time.sleep(2)
    plan = []
    for _ in range(a.rounds):
        for name, delta in variants:
            plan += [("BASE", {}), (name, delta)]
    plan.append(("BASE", {}))
    order = ["BASE"] + [v[0] for v in variants]
    minutes = defaultdict(float)                       # valid measuring time per variant
    stats = defaultdict(lambda: defaultdict(list))     # variant -> device -> [(rssi, snr)]
    discarded = 0
    print(f"{len(plan)} Fenster à {a.seconds}s = {len(plan) * a.seconds // 60} min, Band {a.band}")
    print(f"Ergebnis wird laufend gespeichert: {summary_path.relative_to(root)}")

    def save():
        out = {"band": a.band, "seconds": a.seconds, "rounds": a.rounds,
               "started": time.strftime("%Y-%m-%d %H:%M", time.localtime(t_start)),
               "updated": time.strftime("%Y-%m-%d %H:%M"), "windows_discarded": discarded, "variants": {}}
        for name in order:
            per_model = defaultdict(int)
            for d, v in stats[name].items():
                per_model[d.split("#")[0]] += len(v)
            snr = [x[1] for v in stats[name].values() for x in v if x[1] is not None]
            m = minutes[name]
            out["variants"][name] = {"minutes": round(m, 1), "decodes": sum(per_model.values()),
                                     "per_min": round(sum(per_model.values()) / m, 2) if m else None,
                                     "by_model": dict(per_model), "median_snr": statistics.median(snr) if snr else None,
                                     "params": dict(base, **params_of.get(name, {}))}
        summary_path.write_text(json.dumps(out, indent=1, ensure_ascii=False) + "\n")

    i = 0
    while i < len(plan):
        name, delta = plan[i]
        post(a.host, "/api/rf/tune", dict(base, **delta, durationMs=(a.seconds + 15) * 1000))
        time.sleep(1.5)                      # settle (RSSI averaging) before counting
        col.take()
        with col.lock:
            col.label = name
        t0 = last = time.time()
        slept = False
        while time.time() - t0 < a.seconds:  # 1-s steps: a jump means the Mac was asleep
            time.sleep(1)
            now = time.time()
            if now - last > 10:
                slept = True
            last = now
        with col.lock:
            col.label = None
        ev = col.take()
        if slept:
            discarded += 1
            print(f"  [{i + 1}/{len(plan)}] {name}: Mac war im Ruhezustand – Fenster verworfen, wird wiederholt")
            continue                          # same window again
        n = 0
        with open(raw_path, "a") as f:
            for label, j in ev:
                if j.get("rx_profile") != tune_slot:
                    continue
                n += 1
                stats[label][f"{j.get('model')}#{j.get('id')}"].append((j.get("rssi"), j.get("snr_dB")))
                f.write(json.dumps({"window": i, "variant": label, "t": round(time.time()), "model": j.get("model"),
                                    "id": j.get("id"), "rssi": j.get("rssi"), "snr": j.get("snr_dB")}) + "\n")
        minutes[name] += a.seconds / 60
        save()
        tot = "  ".join(f"{v}:{sum(len(x) for x in stats[v].values())}" for v in order)
        print(f"  [{i + 1}/{len(plan)}] {name}: {n} Dekodierungen   (bisher {tot})")
        i += 1
    post(a.host, "/api/rf/profile", {"rotation": True})

    devices = sorted({d for s in stats.values() for d in s})
    print(f"\nDekodierungen pro Minute (Median RSSI / SNR) je Variante, Slot {tune_slot}:")
    print(f"{'Variante':14}" + "".join(f"{d[:24]:>27}" for d in devices) + f"{'gesamt/min':>12}")
    for name in order:
        m = minutes[name] or 1
        row, tot = f"{name:14}", 0
        for d in devices:
            v = stats[name].get(d, [])
            tot += len(v)
            rs = [x[0] for x in v if x[0] is not None]; sn = [x[1] for x in v if x[1] is not None]
            cell = f"{len(v) / m:5.2f} ({statistics.median(rs) if rs else '-'}/{statistics.median(sn) if sn else '-'})" if v else "    -"
            row += f"{cell:>27}"
        print(row + f"{tot / m:12.2f}")
    save()
    print(f"\nGespeichert: {summary_path}")


if __name__ == "__main__":
    main()
