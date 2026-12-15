#!/usr/bin/env python3
"""Install a firmware image on a running Linkra Duo over the network (OTA).

usage: python3 scripts/ota_update.py [host] [firmware.bin]
       host: argument, else LINKRA_HOST, else linkra-duo.local
       firmware: default .pio/build/linkra-s3-breadboard/firmware.bin

Asks for user, password and 2FA code. The image goes up in chunks (64 KB, size from the device)
(/api/ota/begin, /chunk, /finish): a broken connection only repeats the chunk in
flight, the upload resumes where the device stands. The device checks the SHA-256
and the image before it switches the boot slot, restarts, and keeps the new
version only if it runs healthy for 90 s (otherwise the bootloader returns to the
previous one). Firmware before 0.8.1 has no chunk API: then the image is sent in
one request as before.
"""
import hashlib, json, sys, time, urllib.error, uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import linkra_client as lc

args = [a for a in sys.argv[1:]]
fw = Path(next((a for a in args if a.endswith(".bin")), Path(__file__).resolve().parent.parent /
                ".pio/build/linkra-s3-breadboard/firmware.bin"))
host = next((a for a in args if not a.endswith(".bin")), None)
lc.set_host(host)
data = fw.read_bytes()
if data[:1] != b"\xe9":
    sys.exit(f"{fw} ist kein ESP32-Firmware-Image.")
digest = hashlib.sha256(data).hexdigest()
lc.login()
before = json.loads(lc.req("GET", "/api/system"))
print(f"Gerät: {lc.host}  Version {before.get('version')}  Slot {before.get('partition')}")
print(f"Lade {fw.name} hoch ({len(data) // 1024} KB, SHA-256 {digest[:16]}…)")
t0 = time.time()

def post_json(path, body=None, timeout=30):
    raw = json.dumps(body).encode() if body is not None else b""
    hdr = {"Content-Type": "application/json"} if body is not None else {}
    return json.loads(lc.req("POST", path, raw, hdr, timeout=timeout) or b"{}")

def legacy_upload():
    print("Firmware ohne Stück-Upload – sende in einem Stück (ältere Version).")
    b = uuid.uuid4().hex
    body = (f"--{b}\r\nContent-Disposition: form-data; name=\"firmware\"; filename=\"firmware.bin\"\r\n"
            f"Content-Type: application/octet-stream\r\n\r\n").encode() + data + f"\r\n--{b}--\r\n".encode()
    print(lc.req("POST", "/api/ota", body, {"Content-Type": f"multipart/form-data; boundary={b}"}, timeout=300).decode())

# Chunk API present? (Older firmware matches /api/ota as a prefix, so POST /api/ota/begin
# would land in its single-upload handler – probe with GET /api/ota/status instead.)
try:
    lc.req("GET", "/api/ota/status", timeout=10)
except urllib.error.HTTPError as e:
    if e.code not in (404, 405):
        raise
    legacy_upload()
    print(f"Hochgeladen in {time.time() - t0:.0f} s. Das Gerät startet neu.")
    sys.exit(0)
for attempt in range(10):
    try:
        st = post_json("/api/ota/begin", {"size": len(data), "sha256": digest})
        break
    except urllib.error.HTTPError as e:
        msg = lc.api_error(e).get("message") or str(e)
        if e.code == 503 and attempt < 9:   # running firmware still on probation (90 s after a restart)
            print(f"  {msg} – warte 15 s")
            time.sleep(15)
            continue
        sys.exit(f"Update nicht gestartet: {msg}")

chunk = int(st.get("chunkMax", 32768))
offset = int(st.get("offset", 0))
if offset:
    print(f"Setze eine laufende Übertragung bei {offset // 1024} KB fort.")
retries, last_pct = 0, -1
while offset < len(data):
    piece = data[offset:offset + chunk]
    try:
        st = json.loads(lc.req("POST", f"/api/ota/chunk?offset={offset}", piece,
                               {"Content-Type": "application/octet-stream"}, timeout=30))
        offset = int(st["offset"])
        retries = 0
    except Exception as e:   # connection lost, timeout, 409 (offset) ...
        retries += 1
        if retries > 15:
            sys.exit(f"\nAbbruch nach {retries} Fehlversuchen: {e}")
        time.sleep(min(2 * retries, 10))
        try:   # where does the device stand?
            st = json.loads(lc.req("GET", "/api/ota/status", timeout=10))
            if not st.get("active"):
                st = post_json("/api/ota/begin", {"size": len(data), "sha256": digest})
            offset = int(st.get("offset", offset))
            print(f"\n  Verbindung unterbrochen ({e.__class__.__name__}) – weiter bei {offset // 1024} KB")
        except Exception:
            pass
        continue
    pct = offset * 100 // len(data)
    if pct // 10 != last_pct // 10:
        print(f"  {pct:3d} %", end="", flush=True)
        last_pct = pct
print()
try:
    print(json.dumps(post_json("/api/ota/finish", timeout=60)))
except urllib.error.HTTPError as e:
    sys.exit(f"Update verworfen: {lc.api_error(e).get('message') or e}")
print(f"Hochgeladen und geprüft in {time.time() - t0:.0f} s. Das Gerät startet neu.")
