#pragma once
// Firmware version (semantic). Hardware revision is reported separately (A0.1 = breadboard).
// 0.5.0-beta (2026-11-22): all core functions work end to end – 433/868 reception with
// 377 rtl_433 decoders and receive-profile rotation, wM-Bus T1/C1 incl. Techem, device
// database, Matter-over-Thread bridge to Home Assistant, new web UI. Open for 1.0:
// OTA (partition table), long-term stability (web server stall 2026-11-22 unexplained),
// PCB hardware.
// 0.6.0-beta (2026-11-24): ESP32-C6 / Matter removed; Home Assistant via MQTT with
// auto-discovery (only devices released by the user).
// 0.7.0-beta (2026-11-25): OTA partitions with rollback, WPA2 setup hotspot, P1 robustness
// (pipeline task, supervisor, RMT watchdog), P3 wM-Bus layers/statistics, rtl_433 tuning.
// 0.8.0-beta (2026-11-25): update check against GitHub Releases (web UI + HA update entity,
// one-click install with SHA-256 check), WiFi credentials kept in NVS (release builds carry none).
// 0.8.1-beta (2026-12-15): web UI embedded in the firmware (updates and rollback cover both).
// receive fixes (repeats, inFactory, squelch), 433 retuned, new 868/433 pins.
// 0.8.2-beta (2026-12-22): expert page "Spektrum" (raw CC1101 I/Q, needs a GDO2 wire), equal receive
// time for both 433.92 MHz profiles, Nexus fixes, "Knister" (status ghost) on the overview page.
// Local test builds were called 0.8.3 to 0.8.8; they were never released.
#ifndef LINKRA_FW_VERSION
#define LINKRA_FW_VERSION "0.8.2-beta"
#endif

// GitHub repository whose releases the update check reads ("owner/name"). Forks change it here.
#ifndef LINKRA_UPDATE_REPO
#define LINKRA_UPDATE_REPO "lowsenser/linkra-duo"
#endif
