#pragma once
// LINKRA: decoder-only interface of the vendored rtl_433_ESP library.
//
// The radios (both CC1101) and the pulse capture belong to the firmware
// (src/rf/cc1101_radio, src/rf/rf_capture). They hand finished pulse trains to
// the decoder with explicit metadata; the decoder runs the matching rtl_433
// demodulators in one task and calls back with the JSON of every decoded (or,
// with PUBLISH_UNPARSED, classified) telegram together with that metadata.
//
// Before 0.8.1 the library owned the 433 radio and the metadata travelled in
// overloaded pulse_data_t fields (freq1_hz/freq2_hz/centerfreq_hz) and global
// "currentSignal*" variables.

#include <Arduino.h>
#include <stdint.h>
extern "C" {
#include "pulse_data.h"
}

struct RxMeta {
    uint8_t radio = 0;       // 0 = 433 MHz module, 1 = 868 MHz module
    int16_t profile = -1;    // receive profile index (src/rf/rf_profiles.h), -1 = unknown
    bool fsk = false;        // run the FSK demodulators (else OOK)
    float freqHz = 0;        // frequency the radio was tuned to
    int16_t rssi = -128;     // peak level of the train (dBm)
    int16_t noise = 0;       // noise floor when the train was captured (dBm), 0 = n/a
    int16_t freqEst = 0x7FFF;// CC1101 FREQEST during the train (1 LSB = 1.587 kHz), 0x7FFF = n/a
    uint32_t rxMs = 0;       // millis() at the end of the train (queues may delay the decoding)
    uint32_t train = 0;      // running number of the pulse train (several decoders may accept the same one)
    uint8_t belowLevel = 0;  // 1 = peak below the receive threshold (soft level gate)
};

typedef void (*DecoderCallback)(const char* json, const RxMeta& meta);

// Creates the decoder queues and task (once). The callback runs in the decoder task.
void decoderBegin(DecoderCallback cb);
// Queues one train for decoding and takes ownership of it (heap_caps_calloc'd;
// the decoder frees it). Never blocks: returns false (and frees) if the lane is full.
bool decoderSubmit(pulse_data_t* train, const RxMeta& meta);
bool decoderStarted();

// Statistics per lane [0 = 433 radio, 1 = 868 radio]
extern volatile uint32_t linkraQueueDrops433, linkraQueueDrops868;
extern volatile uint32_t linkraDecN[2][3], linkraDecUs[2][3], linkraDecMax[2][3];  // [lane][<64,<256,>=256 pulses]
extern volatile uint32_t linkraQueueHigh[2];
extern volatile uint32_t linkraStrongUndecoded[32];   // strong undecoded trains per receive profile

struct LinkraUnparsed {
    uint32_t count[2];       // undecoded trains per lane
    uint16_t lastPulses;
    uint32_t lastDurationUs;
    int lastRssi;
    bool lastIs868;
    int lastPulseGap[16];    // first 8 pulse/gap pairs
};
extern LinkraUnparsed linkraUnparsed;

// Diagnostics (web API)
String linkraDecoderProfile(int top);
String linkraRawCaptureDump(int maxTrains, int band /*0=all,433,868*/, bool strong = false);
