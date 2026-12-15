/*
  rtl_433_ESP - 433.92 MHz protocols library for ESP32

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 3 of the License, or (at your option) any later version.
  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with library. If not, see <http://www.gnu.org/licenses/>


  Project Structure

  rtl_433_ESP - Main Class
  decoder.cpp - Wrapper and interface for the rtl_433 classes
  receiver.cpp - Wrapper and interface for RadioLib
  rtl_433 - subset of rtl_433 package

*/

// LINKRA: since 0.8.1 this library is the rtl_433 DECODER only. The radios and the
// pulse capture are part of the firmware (src/rf/cc1101_radio, src/rf/rf_capture);
// interface: rtl_433_decoder.h. The former receiver class (radio init, GDO0
// interrupt, RSSI task, deaf workaround) was removed.

#ifndef rtl_433_ESP_H
#define rtl_433_ESP_H

#include <Arduino.h>

#include "log.h"
#include "tools/aprintf.h"

// Decoder task stack size selection (signalDecoder.cpp)
#ifndef OOK_MODULATION
#  define OOK_MODULATION true
#endif

typedef void (*rtl_433_ESPCallBack)(char* message);

#include "rtl_433_decoder.h"

#endif
