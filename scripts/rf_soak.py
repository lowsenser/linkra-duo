#!/usr/bin/env python3
"""Receive soak test: how many telegrams does the Linkra Duo decode per band and profile?

usage: python3 scripts/rf_soak.py [host] [--minutes 60] [--label name]

Logs in once (user, password, 2FA prompted, never stored), then for the given time
  - reads the live event stream (/api/events) and counts every DECODED telegram by
    band, receive profile and model (no device IDs are kept),
  - polls /api/rf/overview every 60 s for the receiver counters (RMT, queues, width
    gate, wM-Bus, heap).
Writes
  docs/analysis/rf_soak_<label>_<time>.json   summary (aggregated, safe to commit)
  build/rf_soak_<label>_<time>.jsonl          raw overview polls (local only)
Used to compare firmware versions (baseline before the RF refactor, result after).
"""
import argparse, collections, json, sys, threading, time, urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import linkra_client as lc

ROOT = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument("host", nargs="?")
ap.add_argument("--minutes", type=float, default=60)
ap.add_argument("--label", default="soak")
args = ap.parse_args()
lc.set_host(args.host)
lc.login()

stamp = time.strftime("%Y-%m-%d_%H%M")
summary_path = ROOT / "docs" / "analysis" / f"rf_soak_{args.label}_{stamp}.json"
raw_path = ROOT / "build" / f"rf_soak_{args.label}_{stamp}.jsonl"
summary_path.parent.mkdir(parents=True, exist_ok=True)
raw_path.parent.mkdir(parents=True, exist_ok=True)

end = time.time() + args.minutes * 60
lock = threading.Lock()
decoded = collections.Counter()      # (band, profile, model) -> n
classified = collections.Counter()   # (band, profile) -> n
per_10min = collections.Counter()    # (slot, band) -> decoded
stream_errors = 0


def sse_loop():
    global stream_errors
    while time.time() < end:
        try:
            r = urllib.request.Request(f"http://{lc.host}/api/events", headers={"Accept": "text/event-stream"})
            with lc.opener.open(r, timeout=30) as resp:
                event = None
                for raw in resp:
                    if time.time() >= end:
                        return
                    line = raw.decode("utf-8", "replace").rstrip("\r\n")
                    if line.startswith("event:"):
                        event = line[6:].strip()
                    elif line.startswith("data:") and event == "rf_signal":
                        try:
                            d = json.loads(line[5:].strip())
                        except ValueError:
                            continue
                        band = str(d.get("band", "?"))
                        prof = d.get("rx_profile", "?")
                        with lock:
                            if d.get("decoded") is True and not d.get("classified"):
                                decoded[(band, prof, d.get("model", "?"))] += 1
                                per_10min[(int((time.time() - start) // 600), band)] += 1
                            else:
                                classified[(band, prof)] += 1
        except Exception:
            stream_errors += 1
            time.sleep(5)


def poll_loop(raw_file):
    polls = []
    while time.time() < end:
        try:
            ov = json.loads(lc.req("GET", "/api/rf/overview", timeout=20))
            ov["_t"] = round(time.time() - start)
            raw_file.write(json.dumps(ov) + "\n")
            raw_file.flush()
            polls.append(ov)
        except Exception as e:
            print(f"  Abfrage fehlgeschlagen: {e}")
        time.sleep(max(1, min(60, end - time.time())))
    return polls


def module_counters(ov):
    """Flat counters per band from one overview snapshot (fields that exist are kept)."""
    out = {}
    for m in ov.get("modules", []):
        b = str(m.get("band"))
        keep = {k: m[k] for k in ("decoded", "rawSignals", "ignored", "queueDrops", "forcedEnds", "regErrors",
                                  "noiseFloor", "threshold") if isinstance(m.get(k), (int, float))}
        for group in ("rmt", "wmbus", "capture"):
            if isinstance(m.get(group), dict):
                keep.update({f"{group}.{k}": v for k, v in m[group].items() if isinstance(v, (int, float))})
        out[b] = keep
    return out


start = time.time()
print(f"Messung {args.minutes:g} min gegen {lc.host} – Ergebnis: {summary_path.relative_to(ROOT)}")
threading.Thread(target=sse_loop, daemon=True).start()
with open(raw_path, "w") as raw_file:
    polls = poll_loop(raw_file)

first, last = (polls[0], polls[-1]) if polls else ({}, {})
c0, c1 = module_counters(first), module_counters(last)
delta = {b: {k: round(v - c0.get(b, {}).get(k, 0), 1) for k, v in c1[b].items()} for b in c1}
with lock:
    summary = {
        "label": args.label,
        "started": time.strftime("%Y-%m-%d %H:%M", time.localtime(start)),
        "minutes": round((time.time() - start) / 60, 1),
        "firmware": last.get("health", {}).get("version") or last.get("version"),
        "decoded_by_band_profile_model": [
            {"band": b, "profile": p, "model": m, "n": n} for (b, p, m), n in decoded.most_common()],
        "decoded_by_band": {b: sum(n for (bb, _, _), n in decoded.items() if bb == b) for b in {k[0] for k in decoded}},
        "decoded_per_10min": {f"{s * 10}-{s * 10 + 10}min {b}": n for (s, b), n in sorted(per_10min.items())},
        "undecoded_by_band_profile": [{"band": b, "profile": p, "n": n} for (b, p), n in classified.most_common()],
        "counter_delta": delta,
        "health_last": last.get("health"),
        "polls": len(polls),
        "stream_errors": stream_errors,
    }
summary_path.write_text(json.dumps(summary, indent=1, ensure_ascii=False) + "\n")
print(json.dumps({k: summary[k] for k in ("minutes", "decoded_by_band", "decoded_per_10min")}, indent=1, ensure_ascii=False))
print(f"Gespeichert: {summary_path.relative_to(ROOT)} (Rohdaten lokal: {raw_path.relative_to(ROOT)})")
