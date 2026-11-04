#pragma once

#include <Arduino.h>
#include "config.h"

// Fox KeeLoq brute-force companion handler (task C).
//
// The Flipper offloads its KeeLoq manufacturer-key search to a BLE-serial peer
// by sending an 18-byte request (0x10) over its BLE Serial profile and reading
// back 0x11 progress / 0x12 result frames. This module makes the Fox ESP32 that
// peer: when it is connected to the Flipper's BLE serial service and a 0x10
// frame arrives on the notify characteristic, it runs the same 2-frame 2^32
// magic-serial brute the Flipper runs on-device (identical crypto, so results
// match bit-for-bit) but far faster on the 240MHz core, streaming progress back.
//
// Protocol (matches applications/main/subghz/scenes/subghz_scene_keeloq_decrypt.c):
//   REQUEST  0x10 : [0]=0x10 [1]=learn_type [2..5]=fix [6..9]=hop [10..13]=hop2 [14..17]=serial
//   PROGRESS 0x11 : [0]=0x11 [1]=0 [2..5]=keys_tested [6..9]=keys_per_sec
//   RESULT   0x12 : [0]=0x12 [1]=found(1=candidate,2=done) [2..9]=mfkey [18..21]=cnt [26]=learn_type
//   CANCEL   0x13 : [0]=0x13
//
// Extensible: learn_type selects the magic-serial variant (0=Auto 6>7>8).
// Future Hitag2 / Seed offload would add their own request opcodes handled here
// the same way, reusing the BLE transport and task machinery.
//
// BLE-gated: the whole module compiles to nothing when FOX_HAS_BLE==0 (e.g. the
// S2 build with Bluetooth disabled), so non-BT boards are unaffected.

namespace FoxKeeloqBf {
#if FOX_HAS_BLE
// Feed every inbound BLE-serial payload here (from ble_bridge notifyCallback).
// Returns true if it consumed a KeeLoq-BF frame (0x10 request or 0x13 cancel).
bool onBleData(const uint8_t* data, size_t len);
#endif
}
