# Changelog

Alle nennenswerten Änderungen an Linkra Duo. Format angelehnt an
[Keep a Changelog](https://keepachangelog.com/de/1.1.0/), Versionen nach
[Semantic Versioning](https://semver.org/lang/de/). Die Hardware-Revision (A0.1 = Breadboard)
wird getrennt von der Firmware-Version geführt.

## 0.8.2-beta – 2026-12-27

(Lokale Teststände trugen zwischenzeitlich die Nummern 0.8.3 bis 0.8.8. Sie wurden nie
veröffentlicht und sind hier zusammengefasst.)

### Neu
- **Knister**, ein kleiner Geist auf der Übersicht, zeigt, wie es dem Duo und den Sensoren geht
  (Sensor fehlt, starkes Rauschen, Batterie schwach, Somfy-Taste gedrückt, neues Gerät, keine
  Verbindung). Der Grund steht immer dabei. Abschaltbar unter Einstellungen → Darstellung.
- **Expertenseite „Spektrum“**: Frequenz einstellen und live als Spektrum und Wasserfall ansehen.
  433er-Modul 387–464 MHz (Ausschnitt 162–406 kHz), 868er-Modul 779–928 MHz (406–650 kHz),
  5–20 Zeilen/s, Spitze/Mittel, Max-Hold, Schnellwahl, mitlaufende Auto-Skala, Zoom 2×, 4× und 8×.
  Auflösung in Hz wählbar, bis 99 Hz bei 406 kHz Spanne (FFT 256 bis 4096). Feiner heißt auch: Die
  Messung deckt weniger Zeit ab (gemessen rund 40 % bei 397 Hz, 25 % bei 99 Hz), kurze Sendungen
  fehlen dann öfter. Die Oberwellen des I/Q-Takts sind als „Eigenstörung (Takt)“ markiert.
- Grundlage sind echte I/Q-Rohwerte des CC1101 (IOCFG 0x11). Das gewählte Modul empfängt
  währenddessen keine Telegramme. Auch das andere Modul ist gestört: Beim 868er-Spektrum liefert
  das 433er-Modul gar keine Pulse, beim 433er-Spektrum kamen am 868er-Modul in kurzen Messungen nur
  13 bis 27 statt 34 bis 42 Telegramme in 40 s an. 10 s nach der letzten Abfrage geht das Modul von
  selbst in den normalen Empfang zurück.
- **Zusätzliche Drähte nur für diese Seite nötig**: GDO2 (R10 auf dem Modul) an GPIO 1 (433) bzw.
  GPIO 47 (868). Ohne Draht in `config/hardware_breadboard.h` auf -1 setzen; der übrige Empfang
  braucht sie nicht.

### Geändert
- 433: Beide Profile für 433,92 MHz (162 kHz / 12 dB und 203 kHz / 16 dB) bekommen gleich viel
  Empfangszeit, je rund 46 % (vorher 78 % und 13 %). Je nach Pegel liest mal das eine, mal das andere
  mehr Sensoren; schwache Sensoren kamen zuletzt fast nur über das zweite an.

### Behoben
- 433: Rund jedes 256. Telegramm eines Nexus-Sensors besteht zufällig die Prüfsumme von Rubicson und
  erschien als eigenes Gerät „Rubicson-Temperature“. Es zählt jetzt zum Nexus-Sensor, die Luftfeuchte
  wird aus der Prüfsumme zurückgewonnen. Schon gespeicherte Rubicson-Einträge bleiben stehen.
- 433: Sensoren, die jeden Messwert nacheinander als Nexus und als Bresser 3CH senden, erschienen
  als zwei Geräte. Sie werden jetzt nur noch als Nexus-TH geführt. Echte Bresser-3CH-Sensoren
  bleiben eigene Geräte. Ein schon gespeicherter doppelter Bresser-Eintrag bleibt stehen, bekommt
  keine neuen Werte mehr und kann von Hand gelöscht werden.
- 433: Nexus-Sensoren mit einer Feuchte knapp über 100 % (gemessen: 102 %) wurden ganz verworfen.
  101 bis 105 % gelten jetzt als 100 %, höhere Werte bleiben als unplausibel ausgeschlossen.
- Pulserfassung: `pause()` konnte wirkungslos bleiben, wenn gleichzeitig der RMT-Kanal neu angelegt wurde.
- Wasserfall: Namen von Sensoren überlappen sich nicht mehr, wenn mehrere Telegramme kurz
  hintereinander kommen. Der Punkt „Telegramm“ in der Legende ist auch im hellen Design zu sehen.
- Übersicht am Handy: Die Seite ist nicht mehr breiter als der Bildschirm. Die Legende des
  Wasserfalls bricht um, die Sensortabelle scrollt in ihrer Karte.
- Weboberfläche: „Zuletzt gehört“ konnte veraltet sein, wenn der Tab länger im Hintergrund war. Die
  Zeiten werden beim Zurückkommen jetzt aus der Datenbank nachgeladen.

## 0.8.1-beta – 2026-12-15

### Geändert
- **Verdrahtung (Breadboard)**: 868 GDO0 GPIO 6 → 5, 868 MISO GPIO 7 → 9,
  433 MISO GPIO 13 → 14. **Bestehende Aufbauten vor dem Update umstecken.**
- **433 neu abgestimmt** (Antennen waren vertauscht): Heimprofil 162 kHz und 12 dB
  OOK-Entscheidungsschwelle statt 203 kHz / 16 dB. Vergleich mit je rund 10 min: 38 statt 13
  eigenständige Sendungen dreier Sensoren. Das alte Profil läuft als `ook433-92w` kurz mit.
- **Weboberfläche in der Firmware**: `scripts/embed_web.py` bettet `data/` (gzip, 134 KB)
  vor jedem Build in `firmware.bin` ein. Updates – auch aus GitHub-Releases – erneuern
  Firmware und Oberfläche gemeinsam, ein Rollback nimmt beide zurück. `index.html` mit
  Build-ID als ETag, Assets unveränderlich gecacht.
- Die alte Kopie der Oberfläche im LittleFS wird beim ersten Start entfernt
  (nur `/index.html` und `/assets/`).

### Funkteil neu aufgebaut
- **Beide CC1101 laufen über denselben Code**: ein Treiber (`src/rf/cc1101_radio`) mit Sperre
  je Modul, eine Pulserfassung per RMT-Hardware für beide Module (`src/rf/rf_capture`):
  OOK-Telegramme enden nach einer Ruhepause, FSK-Telegramme werden über den Pegel
  geschnitten (2,5 ms Vorlauf aus dem Ring). Ersetzt den Empfangsteil der Bibliothek
  (433), die 868-Interrupt-Routine und `rx433_rmt`.
- `rtl_433_ESP` ist nur noch Decoder (`rtl_433_decoder.h`): Metadaten explizit statt über
  überladene Felder und globale Variablen; beide Bänder werden **abwechselnd** dekodiert
  (vorher hatte 868 immer Vorrang). `"mhz"` in dekodierten Ereignissen stimmt jetzt.
- Zerlegt in Module: Pipeline (`rfPipe`, jetzt für alle Telegramme – Datenbank und MQTT
  laufen nicht mehr im Decoder-Task), wM-Bus, Scheduler mit Befehlswarteschlange (einziger
  Ort, der Module umkonfiguriert), Suchlauf als Zustandsmaschine, Diagnose, schlanke
  Fassade `RFManager`. Host-Tests für Entscheidungs- und Erfassungslogik.
- Pegelprüfung der OOK-Pakete mit Zeitfenster aus den Ring-Zeitstempeln (±2 ms) statt
  einer Schätzung; über `/api/rf/tune` abschaltbar oder „weich“ (`levelGate`, `idleUs`,
  `foldHighUs`). `scripts/tune_matrix.py` nutzt die Anmeldung und kennt neue Varianten
  (u. a. `orig433` = Einstellung vom Projektbeginn).
- `scripts/rf_soak.py`: Empfangsmessung je Band/Profil/Modell für Versionsvergleiche.
- **Wegpunktschreiber** (`src/core/breadcrumb*`): Jeder Funk-Task, die RMT- und wM-Bus-
  Interrupts, MQTT, der Supervisor und jeder Flash-Lösch- oder Schreibvorgang
  (Linker-Wrap auf `esp_partition_*`) halten ihren letzten Schritt im RTC-Speicher fest.
  Dazu kommt je Kern ein Verlauf der letzten 48 seltenen Ereignisse (Profilwechsel,
  RMT-Neustart, Flash-Löschen mit Task-Namen). Ziel ist der harte Hänger mit `int_wdt`, bei
  dem weder Panic-Protokoll noch Core-Dump entstehen. `GET /api/diag/crash` zeigt die Spur
  des vorherigen Laufs unter `crumbs`.
  Feinere Spur: Die OS-Haken von `esp_flash` markieren jedes Fenster mit abgeschaltetem
  Cache (`flashOs`: `flash.osStart`/`flash.osEnd`, in dieser Zeit steht der andere Kern).
  Anlass: In der ersten Spur stand Kern 0 genau 300 ms still, beginnend 3 ms nach einem
  Flash-Schreibvorgang der Datenbank auf Kern 1.
- **Harter Hänger (int_wdt), Korrekturversuch:** Beide Spuren zeigen den Hänger beim
  Beginn eines Flash-Zugriffs, während auf diesem Kern ein RMT-Interrupt weiterläuft.
  Der Interrupt rief am Paketende `rmt_receive()` auf (liegt in dieser Konfiguration im
  Flash) und schrieb in einen Symbolring im PSRAM. Jetzt schreibt er nur in internen RAM
  (Ring 2048 Symbole je Modul) und weckt am Paketende die Erfassungs-Task, die den
  Empfang sofort neu startet. Neue Kennzahl `rmt.armDelayMaxUs` (längste Lücke zwischen
  Paketende und Empfangsbereitschaft).

### Projektpflege
- `scripts/run_tests.sh`: alle Host-Tests (ASan/UBSan) und Web-Tests in einem Aufruf, auch
  in der CI.
- Bibliotheken exakt gepinnt (ArduinoJson 7.4.2, ESPAsyncWebServer 3.9.6, AsyncTCP 3.4.10);
  wirkungslose `-D CONFIG_*`-Flags aus `platformio.ini` entfernt.
- `CLAUDE.md` mit den Betriebsregeln für KI-Assistenten und Mitwirkende.

### Entfernt
- Toter Code: `src/rf/rf_protocols.*`, `patches/rtl_433_ESP_dual_spi.h`.
- `scripts/deploy_web.py` und die Endpunkte `/api/fs/upload`, `/api/fs/delete` (kein
  Schreibzugriff mehr aufs Dateisystem über HTTP). Zum Entwickeln an der Oberfläche:
  `npm run dev` mit Proxy aufs Gerät.

### Behoben
- Wiederholungen einer Aussendung (gleiche Werte innerhalb von 3 s) zählen nur noch einmal und
  bestätigen kein neues Gerät mehr. Fernbedienungen werden wie bisher jedes Mal gemeldet.
- inFactory: ungültige Feuchte-Ziffern werden abgelehnt (Conrad S3318P wurde als inFactory erkannt).
- LaCrosse TX29/35: abgeschnittene Telegramme werden verworfen; FSK-Telegramme mit wenigen
  Pulsen (ab 10 statt 17) erreichen den Decoder, Nachlauf 1,5 statt 0,5 ms.
- Rauschsperre sinkt auch bei Profilen mit kurzer Verweildauer wieder; der Rauschboden wird nach
  jedem Profilwechsel neu gelernt.
- Fehler beim Einstellen eines Profils: ein Wiederholversuch. `activeMs` stimmt bei festem Profil.
- Doku: README, SECURITY und Vorlagen auf den aktuellen Stand gebracht.
- Protokoll zeigt Rauschen, Zugnummer und Messwerte sowie unbestätigte Geräte.

## 0.8.0-beta – 2026-11-25

### Hinzugefügt
- **Update-Prüfung gegen GitHub Releases** (`src/network/update_check.h`): einmal täglich
  (erste Prüfung ~3 min nach dem Start) und auf Knopfdruck; abschaltbar. Pre-Releases werden
  nur angeboten, solange eine Pre-Release-Version läuft. Anzeige unter **Einstellungen →
  Gerät** und als Hinweis in der Kopfzeile.
- **Installation mit einem Klick**: Download von `firmware.bin` per HTTPS, Vergleich mit der
  SHA-256-Prüfsumme `firmware.bin.sha256` aus demselben Release, erst dann Umschalten und
  Neustart; danach greift der Rollback.
- **Home Assistant**: Update-Entität „Firmware“ am Linkra-Duo-Gerät (MQTT). „Installieren“
  aus HA nur, wenn in der Weboberfläche erlaubt (Standard: aus).
- API `GET /api/update`, `POST /api/update/check`, `/install`, `/settings`.
- Workflow `.github/workflows/release.yml`: Tag `v<Version>` baut die Firmware und legt das
  Release mit Prüfsumme an (Tag muss zu `LINKRA_FW_VERSION` passen).
- Host-Test `tests/update_logic_test.cpp` (Versionsvergleich nach SemVer, Release-Auswahl,
  Prüfsummendatei).

### Geändert
- **WLAN-Zugangsdaten werden im Gerät gespeichert** (NVS, bei jeder erfolgreichen
  Verbindung) und beim Start bevorzugt; `config/secrets.h` dient nur noch als Erstwert.
  Release-Builds enthalten keine Zugangsdaten.
- mbedTLS legt seine Puffer im PSRAM an: eine TLS-Verbindung drückte den internen Heap
  vorher auf 27 KB, jetzt bleiben über 60 KB frei.

## 0.7.0-beta – 2026-11-25

### Hinzugefügt
- **OTA-Partitionen** (`ota_0`/`ota_1`) mit **automatischem Rollback**: ein neues Image muss
  90 s mit WLAN laufen, sonst startet beim nächsten Reset wieder das vorige.
- `scripts/ota_update.py` (Update übers Netz), `scripts/migrate_partitions.py` (einmaliger
  Umzug von 0.6.x per USB), gemeinsamer Login in `scripts/linkra_client.py`.
- Setup-Hotspot mit WPA2 und gerätespezifischem Passwort.
- Supervisor mit Heap- und Stack-Telemetrie, RMT-Überwachung, WLAN-Wiederverbindung mit
  Backoff und einmaliger PHY-Neukalibrierung.
- wM-Bus: DLL/ELL/AFL/TPL-Schichten, Fehlerstatistik, Referenzprofil `wmbus-ref`.

### Behoben
- Heap-Korruption durch Pufferüberlauf in `tmpnam` der SQLite-VFS (Absturz beim Start).
- Stacküberlauf im `ipc0`-Task bei der 868-MHz-Initialisierung.
- Plattform fest auf pioarduino 55.03.36 (CI scheiterte an „stable“ = 61.04.00).

## 0.6.0-beta – 2026-11-24

Erstes öffentliches Release.

### Hinzugefügt
- **Anmeldung**: Konto beim ersten Aufruf, PBKDF2-Passwort, Sitzungs-Cookie, CSRF-Schutz,
  Sperre nach Fehlversuchen, optional **TOTP-2FA** mit Wiederherstellungscodes; Zugang per
  BOOT-Taste zurücksetzen (`docs/auth-api.md`). Weboberfläche mit Einrichtungsassistent,
  Anmeldeseite und Reiter „Konto“; `deploy_web.py` meldet sich an.
- Absturzrekorder: letzter Panic im RTC-Speicher, `GET /api/diag/crash` (angemeldet).
- `LICENSE` (GPL-3.0), `THIRD_PARTY_NOTICES.md`, `docs/FLASHING.md`, `requirements.txt`,
  `CONTRIBUTING.md`, `SECURITY.md`, Issue-Vorlagen und CI-Workflow.
- Home Assistant per **MQTT mit Auto-Discovery**: eigener MQTT-Task (ESP-MQTT),
  Warteschlange im PSRAM, Last Will (`linkra/status`), Neuveröffentlichung beim
  Home-Assistant-Neustart.
- Nur vom Nutzer freigegebene Geräte werden veröffentlicht; Löschen eines Geräts entfernt
  auch die Discovery-Einträge.
- API: `GET/POST /api/mqtt`, `GET /api/mqtt/devices`, `POST /api/mqtt/device`.
- Weboberfläche: Reiter „MQTT“.
- Host-Test `tests/ha_discovery_test.cpp` (ASan/UBSan).

### Entfernt
- ESP32-C6 / Matter-over-Thread-Bridge samt C6-Firmware, C6-Routen, C6-Pins und
  C6-Skripten; Matter-Seite in der Weboberfläche.
- Dateisystem-Update über `/api/ota` (überschrieb die Gerätedatenbank).
- Veraltete Skripte und Dokumente, Herstellerhandbuch-PDF, persönliche Editor-Konfiguration.

### Geändert
- Weboberfläche: zentraler Abfrage-Scheduler mit Backoff, Live-Verbindung schließt im
  Hintergrund-Tab, Fehlerabfang, Banner bei Verbindungsverlust, Diagramm- und QR-Bibliothek
  werden nur bei Bedarf geladen, Barrierefreiheit (Kontrast, Tastatur, ARIA).
- Statische Auslieferung nur noch `index.html` und `/assets/*`; Datei-Upload nur angemeldet.
- WLAN: Ländercode DE; NTP bei jeder Verbindung.
- SQLite-Bibliothek als gepatchte Kopie unter `lib/Sqlite3Esp32`.
- Schlüssel-Caches der Gerätedatenbank unter Mutex.
- README neu geschrieben; Lizenzangabe korrigiert (vorher fälschlich MIT).

### Behoben
- wM-Bus: Pufferüberlauf bei Frame B mit L = 128/129 (Absturz per Funk-Telegramm), weitere
  Grenzprüfungen im Parser; Regressions- und Fuzz-Tests.
- rtl_433: Bitpuffer nach jedem Dekodierereignis leeren; M-Bus Mode R (Absturzpfad) deaktiviert.
- Absturz beim Start: SQLite-VFS überlief den `tmpnam`-Puffer (ab ca. 24 Geräten); Start-Task
  fest auf Kern 1 (Stack-Überlauf der IPC-Task beim Einrichten des 868-Interrupts).
- MQTT-API: spezifische Routen werden vor `/api/mqtt` registriert.

## 0.5.0-beta – 2026-11-22

Erste Version, in der alle Kernfunktionen durchgängig laufen.

### Hinzugefügt
- **Empfangsprofile** mit Rotation für beide CC1101 (433 OOK/FSK, 868 FSK 8/17/38 kbit/s,
  868 OOK), Scheduler-Priorität über den Decodern, feste Verweilzeiten; Profil 433,42 MHz
  (Somfy RTS).
- **rtl_433-Decoder** auf Upstream-Stand `f0a8156` (377 statt 276 Decoder).
- **Wireless M-Bus** T1/C1 im CC1101-Paketmodus; Techem FHKV III, MK Radio 3/4, Compact V,
  Vario 451, TSD2 (unverschlüsselt).
- **Gerätedatenbank** (SQLite auf LittleFS) mit Erkennung und Rettung beschädigter Dateien;
  neue Geräte werden erst nach zweitem Empfang innerhalb 15 min bestätigt (Phantom-Filter).
- Roh-Mitschnitt `/api/rf/raw` im rtl_433-Pulsformat, neutrale Klassifizierungs-Labels.
- Wetterstations-Suche auf dem Gerät mit Plausibilitätsfilter und Spitzenpegel.
- Tuning-Werkzeuge: `/api/rf/tune`, FREQEST/SNR je Telegramm, `scripts/tune_matrix.py`.
- CC1101-Register-Wächter (prüft und korrigiert die Profilregister zyklisch).
- Neue Weboberfläche (Preact + Tailwind) mit Standard- und Expertenmodus,
  Einstellungsseite, Wasserfall, 5-Hz-Pegel; Design-Variante „Konsole“ als Standard.
- Matter-over-Thread-Bridge über ESP32-C6 (in 0.6.0-beta wieder entfernt).

### Geändert
- 433-MHz-Erfassung per **RMT-Hardware** statt Interrupt, Paketende nach 10 ms Ruhe,
  Störpulsfilter; Parallelvergleich ISR/RMT.
- 433-OOK: Vorlaufpuffer, Mindestlänge 3 ms, Schwelle +6 dB; einheitliche Empfindlichkeit
  für beide Module.
- Getrennte Decoder-Warteschlangen (868 mit Vorrang), Breitenprüfung vor jedem Decoder.
- Weniger Flash-Schreibzugriffe der Datenbank.
- Secplus-Decoder deaktiviert.

### Behoben
- 868-FSK: Telegrammanfang ging verloren (Vorlaufpuffer im Interrupt); Empfangsende erst
  nach 3 ms unter der Schwelle.
- 433-Empfang: Puffer wurden vor der Übergabe überschrieben; Heap-Hänger im 433-Pfad.
- Diverse Speicherfehler.

## A0.1 – Februar 2026

Ausgangsstand auf dem Breadboard (ESP32-S3 + zwei CC1101, ESP32-C6 für Matter).
