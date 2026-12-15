#pragma once
// RF diagnostics: the 868 receive trace (every reception attempt with its outcome)
// and – in rf_diag.cpp – the status JSON of RFManager (/api/rf/overview, /profiles,
// /diag433, /diag868).
#include <Arduino.h>

// kind: P profile, Q queued to the decoder, I ignored (too short), A aborted, D decoded
void rfTrace868(char kind, uint32_t durUs, uint16_t pulses, int rssi, int thr, int noise, const char* tag);
String getTrace868(uint32_t sinceMs);   // CSV
