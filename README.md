<p align="center">
  <img src="assets/brand/LINKRA_DUO_produkt_schwarz.png" alt="Linkra Duo" width="320">
</p>

# Linkra Duo – RF-Gateway für 433 und 868 MHz

> **English summary:** Linkra Duo is an open-source (GPL-3.0) RF gateway built on an
> ESP32-S3 with two CC1101 transceivers. It receives 433 MHz and 868 MHz sensor
> telegrams, decodes them with a port of [rtl_433](https://github.com/merbanan/rtl_433)
> (377 decoders) and Wireless M-Bus (T1/C1, incl. unencrypted Techem meters), keeps a
> device database (SQLite on LittleFS), shows everything in a Preact web UI
> (with Knister, a little ghost that tells you how your sensors are doing) and publishes
> released devices to Home Assistant via MQTT auto-discovery. Status: **beta (0.8.2-beta)**,
> breadboard hardware, web UI and API protected by login with optional TOTP 2FA.
> Documentation is in German.
> **Only receive and forward your own devices** – listening to other people's radio
> traffic may be illegal where you live.

**Status:** Firmware `0.8.2-beta`, Hardware-Revision A0.1 (Breadboard). Das Projekt ist in
aktiver Entwicklung und **nicht** für den produktiven Einsatz gedacht – siehe
[Bekannte Einschränkungen](#bekannte-einschränkungen).

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/screenshots/uebersicht-dunkel.webp">
    <img src="assets/screenshots/uebersicht-hell.webp" alt="Übersicht der Weboberfläche: Der Geist Knister meldet „Alle 3 Sensoren sind da. Ich höre zu.“, darunter der Wasserfall für 433 und 868 MHz" width="800">
  </picture>
  <br><sub>Die Übersicht mit Knister (Beispieldaten aus dem Simulator)</sub>
</p>

## Was ist Linkra Duo?

Ein kleines Gateway, das Funktelegramme von Wettersensoren, Thermometern,
Fernbedienungen und Verbrauchszählern empfängt, dekodiert und im Heimnetz bereitstellt –
lokal, ohne Cloud. Zwei getrennte Funkmodule hören gleichzeitig auf 433 MHz (OOK/FSK)
und 868 MHz (FSK, wM-Bus).

## Funktionen (Stand 0.8.2-beta)

| Bereich | Stand |
|---|---|
| 433-MHz-Empfang | CC1101 #1, im Normalbetrieb OOK: 433,92 MHz mit 162 und 203 kHz Filterbreite im gleichmäßigen Wechsel, dazwischen kurz 433,42 MHz (Somfy); FSK nur als Testprofil |
| 868-MHz-Empfang | CC1101 #2, FSK (8/17/38 kbit/s) und OOK, Empfangsprofile mit Rotation |
| Erfassung | Beide Module mit demselben Treiber und derselben Pulserfassung (RMT-Hardware, OOK nach Ruhepause, FSK nach Pegel mit Vorlauf), gemeinsamer rtl_433-Decoder mit fairer Bedienung beider Bänder |
| Decoder | rtl_433-Portierung mit 377 Decodern (Upstream-Stand `f0a8156`) |
| Wireless M-Bus | T1/C1 (Frame A/B, CRC), Techem FHKV III, MK Radio 3/4, Compact V, Vario 451, TSD2 – nur **unverschlüsselte** Telegramme |
| Gerätedatenbank | SQLite auf LittleFS; neue Geräte erst nach zweitem Empfang innerhalb 15 min (Phantom-Filter, Wiederholungen derselben Aussendung zählen nicht); Reparatur beschädigter Datenbanken |
| Weboberfläche | Preact + Tailwind: Übersicht, Live-Ansicht, Geräte, Funk/Profile, Spektrum mit Wasserfall, MQTT, System, Standard- und Expertenmodus |
| Knister | Kleiner Geist auf der Übersicht, zeigt den Zustand auf einen Blick: Sensor fehlt, Batterie schwach, starkes Rauschen, Somfy-Taste gedrückt, neues Gerät, keine Verbindung. Abschaltbar |
| Home Assistant | MQTT mit Auto-Discovery, nur vom Nutzer freigegebene Geräte (Temperatur, Feuchte, Batterie, Signalstärke, zuletzt gesehen) |
| Updates | Firmware übers Netz mit automatischem Rollback; tägliche Prüfung auf neue Releases auf GitHub (abschaltbar), Installation mit einem Klick inkl. SHA-256-Prüfung, auch als Update-Entität in Home Assistant |
| Werkzeuge | Roh-Mitschnitt im rtl_433-Pulsformat, Wetterstations-Suche, A/B-Tuning (`scripts/tune_matrix.py`) |

### Bekannte Einschränkungen

- **Nur HTTP:** Web-UI und API sind durch Anmeldung (optional mit 2FA) geschützt, laufen
  aber unverschlüsselt. Nur in einem vertrauenswürdigen Netz betreiben, nicht aus dem
  Internet erreichbar machen.
- **Setup-Hotspot:** Scheitert die WLAN-Verbindung, startet der Hotspot `Linkra-Duo-Setup`
  (WPA2, Passwort pro Gerät, steht im seriellen Log; Web-UI unter `http://192.168.4.1`).
- **Firmware-Updates** laufen über das Netz mit automatischem Rollback (Weboberfläche,
  Update von GitHub oder `scripts/ota_update.py`). Die Weboberfläche ist in die Firmware
  eingebettet und wird mit jedem Update erneuert.
  Geräte mit 0.6.x ziehen einmalig per USB auf die OTA-Aufteilung um (siehe
  [`docs/FLASHING.md`](docs/FLASHING.md), Abschnitt 6).
- **Update-Prüfung:** Das Gerät fragt einmal täglich die Release-Liste auf GitHub ab
  (dabei sieht GitHub die IP-Adresse). Abschaltbar unter Einstellungen → Gerät;
  installiert wird nie automatisch.
- **WLAN-Zugangsdaten** stehen beim ersten Start aus `config/secrets.h` zur Verfügung und
  werden nach der ersten Verbindung im Gerät gespeichert.
- **Nur Breadboard-Hardware:** Die Umgebung `linkra-s3-pcb` ist nicht gepflegt und baut
  derzeit nicht.
- Verschlüsselte wM-Bus-Telegramme (AES, Mode 5/7) werden nicht entschlüsselt.
- **Reifendrucksensoren (TPMS):** Decoder sind enthalten, die meisten Sensoren senden aber in
  FSK. Auf 433 MHz läuft im Normalbetrieb nur OOK, sie werden daher meist nicht empfangen.
- Jedes Modul empfängt immer nur ein Profil. Während eines Nebenprofils gehen Sendungen des
  Hauptprofils verloren.

## Praxistest (Dezember 2026)

Alle Werte stammen von einem einzelnen Gerät (Breadboard, Hardware A0.1) in einer Wohnumgebung und
hängen stark von Standort, Antenne und den Sensoren in der Nähe ab.

**Dauerlauf:** Eine Vorabfassung von 0.8.2-beta lief rund 75 Stunden ohne Absturz. Der interne Speicher
fiel nie unter 57 KB frei, MQTT verband sich dreimal neu und verlor dabei keine Nachricht.

**Empfangseinstellungen im Vergleich:** `scripts/tune_matrix.py` wechselt alle 5 Minuten zwischen der
heutigen Einstellung und einer Variante. So treffen Schwankungen über den Tag beide gleichermaßen.

| Band | Einstellung | Messzeit | Telegramme | pro Minute |
|---|---|---|---|---|
| 433 | **Hauptprofil, 162 kHz (Standard)** | 35 min | 72 | 2,06 |
| 433 | Hauptprofil, weichere Pegelschwelle | 10 min | 21 | 2,10 |
| 433 | **Zweitprofil, 203 kHz (Standard)** | 10 min | 9 | 0,90 |
| 433 | Zweitprofil, weichere Pegelschwelle | 10 min | 10 | 1,00 |
| 868 | **Rauschsperre ab 6 Störungen/s (Standard)** | 245 min | 41 | 0,17 |
| 868 | Rauschsperre ab 20 Störungen/s | 240 min | 34 | 0,14 |

- Keine Variante war erkennbar besser, die Standardwerte bleiben deshalb unverändert. Die Messzeiten
  bei 433 sind kurz, kleine Unterschiede sind dort Zufall.
- Bei 433 empfängt das Zweitprofil weniger Telegramme, aber auch Sensorkennungen, die im Hauptprofil
  nicht auftauchten. Darum wechselt Linkra Duo zwischen beiden.
- Bei 868 wurde nur das Profil mit 17,24 kbit/s (LaCrosse) gemessen, mit zwei schwachen Sensoren bei
  etwa −88 dBm. Wireless M-Bus war nicht Teil des Vergleichs.

Zusammengefasste Messwerte ohne Gerätekennungen: [433 MHz](docs/analysis/tune_433_2026-12-26_1112.json),
[868 MHz](docs/analysis/tune_868_2026-12-26_2031.json).

## Rechtlicher Hinweis

Linkra Duo ist dafür gedacht, **die eigenen** Funksensoren und Zähler zu empfangen und
weiterzugeben. Das Abhören und Weitergeben fremder Funksignale (z. B. Zähler der
Nachbarn) kann je nach Land verboten sein – in Deutschland u. a. nach § 5 TDDDG
(früher § 89 TKG) und nach dem Datenschutzrecht. Nutze die Gerätefreigabe so, dass nur
deine eigenen Geräte gespeichert und weitergeleitet werden. Dies ist keine Rechtsberatung.

## Hardware

| Bauteil | Typ |
|---|---|
| Mikrocontroller | ESP32-S3 DevKitC-1 **N16R8** (16 MB Flash, 8 MB Octal-PSRAM) |
| Funkmodul 433 MHz | CC1101, EBYTE **E07-400MBL-01** (433-MHz-Variante) |
| Funkmodul 868 MHz | CC1101, EBYTE **E07-900MBL-01** (868/915-MHz-Variante) |
| Antennen | je eine passende Antenne für 433 bzw. 868 MHz |

Datenblatt und Handbuch der E07-x00MBL-01 gibt es beim Hersteller:
<https://www.cdebyte.com/> (Produktsuche „E07-400MBL-01“ bzw. „E07-900MBL-01“). Beide Module
werden nach demselben Schema angeschlossen. Das Handbuch ist aus
urheberrechtlichen Gründen nicht im Repository enthalten.

### Pinbelegung (Breadboard, `platformio.ini` / `config/hardware_breadboard.h`)

Beide Module haben einen **eigenen** SPI-Bus.

| Signal | CC1101 #1 (433 MHz) | CC1101 #2 (868 MHz) |
|---|---|---|
| CSn | GPIO 4 | GPIO 10 |
| SCK | GPIO 12 | GPIO 18 |
| MISO | GPIO 14 | GPIO 9 |
| MOSI | GPIO 11 | GPIO 17 |
| GDO0 (Daten/Interrupt) | GPIO 3 | GPIO 5 |
| VCC / GND | 3,3 V / GND | 3,3 V / GND |

> [!IMPORTANT]
> **Ab 0.8.1 geänderte Pins:** 433 MISO GPIO 13 → **14**, 868 GDO0 GPIO 6 → **5**,
> 868 MISO GPIO 7 → **9**. Bestehende Aufbauten vor dem Update umstecken, sonst wird kein
> Funkmodul richtig erkannt. Beim Zurückgehen auf eine ältere Version gilt die alte Belegung.

Die Antennen nicht vertauschen: 433-MHz-Antenne an die E07-400MBL-01, 868-MHz-Antenne an die
E07-900MBL-01.

Hinweis zu den E07-x00MBL-01: Pin 6 der Stiftleiste (GDO2) läuft über den STM8 des Moduls und
liefert dort kein Signal; für den normalen Empfang braucht Linkra nur **Pin 7 (GDO0)**.
Nur die Expertenseite „Spektrum“ braucht zusätzlich GDO2, direkt am Modul abgegriffen (Widerstand R10):
433 an GPIO 1, 868 an GPIO 47. Ohne diese Drähte `CC1101_GDO2_*` in `hardware_breadboard.h` auf -1 setzen. Die LED-Pins 35–37 in `hardware_breadboard.h`
kollidieren beim N16R8 mit dem Octal-PSRAM und werden nicht benutzt.

## Bauen

Voraussetzungen: [PlatformIO Core](https://platformio.org/) (CLI oder VS-Code-Erweiterung),
Node.js ≥ 18, Python 3.10–3.13.

```bash
# 1. WLAN-Zugangsdaten
cp config/secrets.example.h config/secrets.h      # dann SSID/Passwort eintragen (wird nicht eingecheckt)

# 2. Firmware bauen
pio run -e linkra-s3-breadboard
#   -> .pio/build/linkra-s3-breadboard/firmware.bin

# 3. Weboberfläche bauen (Ausgabe nach data/)
cd web && npm ci && npm run build && cd ..

# 4. Python-Werkzeuge (esptool, pyserial)
python3 -m venv .venv && . .venv/bin/activate && pip install -r requirements.txt
```

### Tests

```bash
# Web
cd web && npm test && cd ..

# Host-Tests der Firmware-Logik (ASan/UBSan)
scripts/run_tests.sh host

# Host- und Web-Tests zusammen
scripts/run_tests.sh
```

## Flashen und Web-Deploy

> [!CAUTION]
> **Niemals `pio run -t uploadfs`** verwenden. Das überschreibt das komplette LittleFS –
> inklusive Gerätedatenbank und Einstellungen. Auch `pio run -t upload` ist auf einem
> eingerichteten Gerät nicht empfohlen (schreibt zusätzlich in den NVS-Bereich).

Kurzfassung (Details, Erstinstallation und Wiederherstellung in
[`docs/FLASHING.md`](docs/FLASHING.md)):

```bash
# Firmware über das Netz (OTA mit automatischem Rollback):
python3 scripts/ota_update.py linkra-duo.local
```

Die Weboberfläche ist in die Firmware eingebettet (`scripts/embed_web.py`), ein eigener
Upload entfällt.

Nach dem Start ist das Gerät unter `http://linkra-duo.local` (mDNS) bzw. der vom Router
vergebenen IP erreichbar.

## Home Assistant (MQTT)

1. In Home Assistant einen MQTT-Broker einrichten (z. B. Add-on „Mosquitto broker“) und
   die MQTT-Integration aktivieren.
2. In der Linkra-Weboberfläche unter **MQTT** Broker-Adresse, Port, Benutzer und Passwort
   eintragen und aktivieren.
3. Unter **MQTT** oder **Geräte** die gewünschten gespeicherten Sensoren freigeben. Nur
   freigegebene Geräte werden veröffentlicht; sie erscheinen in Home Assistant unter
   *Einstellungen → Geräte & Dienste → MQTT*.

Topics (Standardwerte):

| Topic | Inhalt |
|---|---|
| `linkra/status` | `online` / `offline` (retained, Last Will) |
| `linkra/sensor/<gerät>/state` | JSON mit Messwerten je Gerät |
| `homeassistant/<komponente>/<knoten>/<gerät>_<wert>/config` | Auto-Discovery (retained) |

Die frühere Matter-Anbindung über einen ESP32-C6 wurde mit 0.6.0-beta entfernt.

## Anmeldung

Beim ersten Aufruf der Web-UI wird ein Benutzerkonto angelegt. Danach sind Web-UI und API
nur angemeldet erreichbar (Sitzungs-Cookie, Schutz vor fremden Webseiten, Sperre nach
Fehlversuchen). Optional: Zwei-Faktor-Authentifizierung per Authenticator-App (TOTP) mit
10 Wiederherstellungscodes, einzurichten unter Einstellungen → Konto.

Passwort vergessen: **innerhalb der ersten 60 Sekunden nach dem Einschalten** die BOOT-Taste
10 Sekunden gedrückt halten. Das löscht nur die Anmeldedaten; Geräte, WLAN und MQTT bleiben.
Details: [`docs/auth-api.md`](docs/auth-api.md).

## Projektstruktur

```
├── src/                 Firmware (Arduino auf ESP-IDF, PlatformIO)
│   ├── core/            Start, Event-Bus, Konfiguration, Version
│   ├── rf/              Funk: CC1101-Treiber, Pulserfassung, Pipeline, Profile, wM-Bus, Suchlauf
│   ├── storage/         Gerätedatenbank (SQLite auf LittleFS)
│   ├── integration/     MQTT und Home-Assistant-Discovery
│   ├── network/         WLAN, Webserver, REST-API, SSE
│   └── hardware/        LEDs, SPI
├── lib/rtl_433_ESP_433/ rtl_433-Decoder (aus rtl_433_ESP, nur noch Decoder)
├── config/              Pinbelegung je Hardware, secrets.example.h
├── partitions/          Partitionstabelle (16 MB)
├── web/                 Weboberfläche (Vite + Preact + Tailwind), Tests in web/tests
├── data/                gebaute Weboberfläche (wird beim Firmware-Build eingebettet)
├── tests/               Host-Tests (C++)
├── scripts/             ota_update.py, embed_web.py, migrate_partitions.py, build_web.py, tune_matrix.py
├── docs/                FLASHING.md, auth-api.md, web-ui.md, Messergebnisse, Archiv
└── assets/              Logos (brand/) und Screenshots (screenshots/)
```

## Mitmachen, Sicherheit, Änderungen

- [CONTRIBUTING.md](CONTRIBUTING.md) – wie du beitragen kannst
- [SECURITY.md](SECURITY.md) – Sicherheitslücken melden
- [CHANGELOG.md](CHANGELOG.md) – Versionshistorie

## Lizenz

Linkra Duo steht unter der **GNU General Public License v3.0** – siehe [`LICENSE`](LICENSE).
Die Firmware enthält rtl_433 (GPL-2.0-or-later) und rtl_433_ESP (GPL-3.0); alle
Fremdkomponenten mit Lizenz und Quelle stehen in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
