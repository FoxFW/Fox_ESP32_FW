#include <stdint.h>

// OPT-IN: raw 802.11 management-frame TX (deauth / disassoc).
//
// Espressif's shipped libnet80211.a restricts esp_wifi_80211_tx() to a
// whitelist (beacon, probe req/resp, action, non-QoS data) and silently
// drops the rest - including deauth (0xC0) - logging on the serial as
// "wifi:unsupport frame type: 0c0". The gatekeeper
// ieee80211_raw_frame_sanity_check() is a STRONG symbol in the library on
// arduino-esp32 3.x/4.x, so an override only links with the linker flag
// -Wl,-z,muldefs (which lets our definition win over the library's).
//
// This override is OFF by default (guarded by FOX_ENABLE_RAW_TX) so a plain
// "git clone + stock Arduino IDE + compile" builds with zero extra steps
// and the deauth/disassoc attacks simply don't transmit. To ENABLE them,
// opt in by creating platform.local.txt next to the esp32 core's
// platform.txt (<Arduino15>/packages/esp32/hardware/esp32/<version>/) with:
//
//   compiler.cpp.extra_flags=-DFOX_ENABLE_RAW_TX
//   compiler.c.elf.extra_flags=-Wl,-z,muldefs
//
// See README ("Enabling WiFi attack frames"). Note: 802.11w / PMF APs
// ignore deauth regardless, so this mostly affects older/unprotected APs.
#ifdef FOX_ENABLE_RAW_TX
extern "C" int ieee80211_raw_frame_sanity_check(int32_t arg, int32_t arg2, int32_t arg3) {
  return 0;
}
#endif
