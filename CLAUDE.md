# Linkra Duo – Hinweise für KI-Assistenten und Mitwirkende

ESP32-S3-Funkgateway: zwei CC1101 (433 MHz OOK, 868 MHz FSK/wM-Bus), rtl_433-Decoder,
SQLite-Gerätedatenbank, Preact-Weboberfläche (in die Firmware eingebettet), Home Assistant
per MQTT mit Auto-Discovery. Arduino auf ESP-IDF 5.5 (pioarduino 55.03.36).

## Harte Regeln

- **Niemals `pio run -t uploadfs`** – überschreibt das LittleFS samt `devices.db`.
- **`pio run -t upload` auf eingerichteten Geräten vermeiden** – schreibt `boot_app0.bin`
  nach `0xe000` in den NVS-Bereich (Einstellungen, Anmeldung, WLAN).
- Updates: `python3 scripts/ota_update.py <host> [firmware.bin]` (Rollback-Schutz) oder
  per USB nach `docs/FLASHING.md` 1c (otadata löschen, App nach `0x10000`).
- `config/secrets.h` nie öffnen, ausgeben oder einchecken (Vorlage `secrets.example.h`).
- Keine echten Zähler-/Funk-IDs, IP- oder MAC-Adressen in Tests, Doku oder Commits.
- Anmeldung und 2FA am Gerät erledigt der Mensch selbst; Passwörter und Codes nie
  entgegennehmen oder in Skripte schreiben.
- Gerätedaten (Datenbank, NVS) nie ohne Rückfrage löschen; vor riskanten Flash-Arbeiten
  eine Sicherung ziehen (`scripts/migrate_partitions.py backup`).

## Bauen und Testen

```bash
cd web && npm ci && npm run build && cd ..    # data/ (wird beim Firmware-Build eingebettet)
pio run -e linkra-s3-breadboard               # Firmware; Python 3.10–3.13 nötig
scripts/run_tests.sh                          # Host-Tests (ASan/UBSan) + Web-Tests
```

- Logik ohne Arduino-Abhängigkeit schreiben und mit einem Host-Test in `tests/` absichern
  (`scripts/run_tests.sh` ergänzen).
- Plattform und Bibliotheken sind exakt gepinnt; Versionswechsel sind eigene Änderungen.
- `-D CONFIG_*` in `platformio.ini` wirkt nicht auf die vorkompilierten IDF-Bibliotheken.

## Aufbau des Funkteils (`src/rf/`)

| Modul | Aufgabe | Task |
|---|---|---|
| `cc1101_radio` | ein Treiber für beide CC1101 (433 und 868), Sperre je Modul | – |
| `rf_capture` + `capture_logic` | RMT-Pulserfassung beider Module, Rauschboden, OOK-/FSK-Framing | `rfCapture` |
| `lib/rtl_433_ESP_433` | nur noch Decoder (`rtl_433_decoder.h`), beide Spuren fair | `rfDecoder` |
| `rf_pipeline` + `rf_logic` | Plausibilität, Bestätigung, Datenbank, MQTT, Live-Ereignisse | `rfPipe` |
| `wmbus_radio` + `wmbus` | wM-Bus-Paketmodus (868) und Dekodierung | `wmbus` |
| `rf_scheduler` + `rf_scan` | Profilrotation, Pin/Tune, Register-Wächter, Suchlauf; einziger Ort, der Module umkonfiguriert | `rfProfiles` |
| `iq_spectrum` + `iq_logic` | I/Q-Schnappschüsse über die Kamera-Schnittstelle, FFT, Wasserfallzeilen; leiht sich ein Modul vom `rf_scheduler` | `iqSpec` (nur bei Bedarf) |
| `rf_diag` | Status-JSON, 868-Trace | – |
| `rf_manager` | schlanke Fassade für Webserver und Start | – |

Reine Logik (`rf_logic`, `capture_logic`, `iq_logic`, `wmbus`) hat Host-Tests in `tests/`.

## Speicher und Nebenläufigkeit

- Interner Heap ist knapp (~85 KB frei). Große Puffer in PSRAM (`heap_caps_malloc(...,
  MALLOC_CAP_SPIRAM)`; `malloc` > 512 B landet automatisch dort, mbedTLS ebenso).
- Task-Stacks bleiben intern (Flash-Zugriffe schalten den PSRAM-Cache ab). Selten
  gebrauchte Tasks nur bei Bedarf starten (siehe `update_check.cpp`).
- Funkpfad nie blockieren: Arbeit über Queues an eigene Tasks geben (MQTT, Pipeline).
- Task-Namen ≤ 15 Zeichen (FreeRTOS kürzt, `xTaskGetHandle` findet sonst nichts).

## Versionen und Releases

- Version in `src/core/version.h` (`LINKRA_FW_VERSION`) und `CHANGELOG.md`; kleine
  Schritte (Patch-Stelle je Release), größere Sprünge nur nach Absprache.
- Release: Tag `v<Version>` → `.github/workflows/release.yml` baut `firmware.bin` und
  `firmware.bin.sha256`; Geräte finden es über die Update-Prüfung.

## Sprache

Weboberfläche, Doku und Commit-Nachrichten auf Deutsch; Code-Kommentare bevorzugt Englisch.
