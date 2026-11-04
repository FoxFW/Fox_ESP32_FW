#pragma once

#include <Arduino.h>

#include "fox_reply.h"

// FoxPandora - modal bridge to an on-ESP32 Pandora D-605 keyfob emulator.
//
// Ported from D4C1-Labs/arm-cortex-m3-emulator-for-flipper (originally ESP-IDF)
// into this Arduino firmware. The emulator CORE is portable C and compiles here
// unchanged:
//     pandora_thumb_core.c   Thumb-2 (Cortex-M3) interpreter (same core the
//                            Flipper PandoraARM app uses)
//     pandora_emulator.c     EFM32 keyfob hardware model (OLED, GPIO, Si4432,
//                            timers, knock-code auto-unlock)
//     pandora_ihex.c         incremental Intel-HEX parser (stream .hex in)
//     pandora_protocol.h     UART wire protocol (shared byte-for-byte with the
//                            Flipper "[ESP32] Pandora" companion .fap)
// This module replaces the IDF app_main + IDF UART driver with a modal loop that
// runs the binary Pandora protocol over the shared UART0 (Arduino Serial).
//
// USAGE: the "pandora" AT command enters the bridge, but ONLY on the physical
// UART (not the FoxLAB HTTP/WebSocket dispatch path - the Flipper companion needs
// the real serial link). On entry Fox prints "PANDORA ENTER <baud>", switches
// UART0 to the binary protocol at PANDORA_BAUD, and BLOCKS (Fox's other loops
// pause) until the companion sends PROTO_MSG_STOP or the link goes idle; then
// UART0 is restored to the AT console at SERIAL_BAUD and Fox prints "PANDORA EXIT".
//
// The Flipper companion must handshake into this mode: send "pandora\n" at
// SERIAL_BAUD, wait for "PANDORA ENTER <baud>", switch to that baud, then drive
// the protocol (PING / FW_BEGIN+CHUNK+END / UNLOCK / BTN / RF...). See the
// companion app (FoxFW applications/fox/pandora_esp32).
//
// MEMORY: a loaded firmware needs ~120 KB (image ~85 KB + 32 KB emulated RAM +
// core). If WiFi/BLE are active the internal heap may be too low; emu_init then
// fails and the companion gets FW_ACK ok=0. Stop heavy features first if so.
namespace FoxPandora {

// Returns true if it handled `line` (the "pandora" command). On the physical
// UART this runs the whole modal session before returning.
bool handleCommand(const String& line, Print& out = Serial);

}  // namespace FoxPandora
