#pragma once

#include <Arduino.h>
#include "config.h"

// Fox Fiat V1 (Hitag2 BCM) key x epoch sweep companion handler.
//
// The Flipper's Fiat "Hitag" recover runs L1 (first 8 known keys x 2^18 epochs,
// ~78s on the M4). If L1 misses and an ESP32 is connected, it offloads L2 (the
// remaining keys [8,95) x epochs) to this handler, which runs the SAME Fiat BCM
// authenticator the Flipper matches against (bit-identical results) but far faster.
//
// Protocol (matches subghz_scene_fiat_v1_recover.c):
//   REQUEST  0x20 : [0]=0x20 [1..4]=uid [5]=button [6..7]=control [8..11]=hop [12]=key_start [13]=key_end
//   PROGRESS 0x21 : [0]=0x21 [1]=pct [2..5]=combos_tested
//   RESULT   0x22 : [0]=0x22 [1]=found(1/0) [2..7]=key[6] [8..11]=epoch
//   CANCEL   0x23 : [0]=0x23
//
// BLE-gated: compiles to nothing when FOX_HAS_BLE==0 (e.g. the S2 build).

namespace FoxFiatBf {
#if FOX_HAS_BLE
// Feed every inbound BLE-serial payload here (from ble_bridge notifyCallback).
// Returns true if it consumed a Fiat-BF frame (0x20 request or 0x23 cancel).
bool onBleData(const uint8_t* data, size_t len);
#endif
}
