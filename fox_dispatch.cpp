#include "fox_dispatch.h"
#include "config.h"

#include "settings.h"
#include "ble_bridge.h"
#include "ble_attack.h"
#include "ble_tags.h"
#include "wifi_recon.h"
#include "wifi_attack.h"
#include "http_bridge.h"
#include "script_engine.h"
#include "rfid.h"
#include "subghz.h"
#include "ir.h"
#include "gps.h"
#include "fox_portal.h"
#include "discord.h"
#include "fox_csi.h"
#include "gemini.h"
#include "fox_lab.h"
#include "pandora.h"

// Split out of Fox_ESP32_FW.ino (task #10) so a plain .cpp file - not the
// .ino itself - owns this definition. The Arduino IDE's automatic function-
// prototype insertion scans the .ino for top-level function signatures and
// has known trouble with functions defined inside a namespace block there;
// keeping this in an ordinary .cpp sidesteps that entirely, the same way
// every other subsystem's handleCommand() already does.

namespace FoxDispatch {

void handleCommand(const String& line, Print& out) {
#pragma push_macro("Serial")
#undef Serial
#define Serial out
  if (line == "AT") {
    Serial.println("OK");
    return;
  }

  if (line == "info") {
    Serial.print("Fox ESP32 Firmware v" FOX_FIRMWARE_VERSION " (");
    Serial.print(ESP.getChipModel());
    Serial.println(")");
    return;
  }

  if (line == "CAPS") {
    // HASBLE: must stay the LAST line here - the foxlab web UI's CAPS reader collects lines
    // until the first "HASBLE:" and stops, so any new cap line goes ABOVE it to stay visible.
    Serial.print("CHIP:"); Serial.println(ESP.getChipModel());
    Serial.print("FWVERSION:"); Serial.println(FOX_FIRMWARE_VERSION);
    Serial.print("HASRFID:"); Serial.println(FOX_HAS_RFID ? "1" : "0");
    Serial.print("HASSUBGHZ:"); Serial.println(FOX_HAS_SUBGHZ ? "1" : "0");
    Serial.print("HASIR:"); Serial.println(FOX_HAS_IR ? "1" : "0");
    Serial.print("HASGPS:"); Serial.println(FOX_HAS_GPS ? "1" : "0");
    Serial.print("HASLAB:"); Serial.println(FOX_HAS_LAB ? "1" : "0");
    Serial.print("HASPSRAM:"); Serial.println(FOX_HAS_PSRAM_SUPPORT ? "1" : "0");
    Serial.print("HASBLE:"); Serial.println(FOX_HAS_BLE ? "1" : "0");
    return;
  }

  if (line == "STATUS") {
    Serial.print("UPTIME:"); Serial.println(millis() / 1000);
    Serial.print("HEAP:"); Serial.println(ESP.getFreeHeap());
    Serial.print("MINHEAP:"); Serial.println(ESP.getMinFreeHeap());
#if FOX_HAS_PSRAM_SUPPORT
    Serial.print("PSRAM:"); Serial.println(ESP.getFreePsram());
#endif
    Serial.print("CHIP:"); Serial.println(ESP.getChipModel());
    Serial.print("FWVERSION:"); Serial.println(FOX_FIRMWARE_VERSION);
    Serial.println("STATUSDONE");
    return;
  }

  if (line == "HELP" || line == "COMMANDS") {
    Serial.println("HELP: categories below; the FoxLAB web UI lists every command in full.");
    Serial.println("SYS: info, CAPS, STATUS, HELP, SETTINGS, SETTINGS:ATTACKS|PROFANITY:ON/OFF");
    Serial.println("WIFI: WIFISCANAP, WIFISCANSTA, WIFISCANALL, WIFILIST:AP|STA, WIFISELECT:AP|STA:<n>, WIFIAPINFO:<n>, WIFICHANNEL[:<n>]");
    Serial.println("WIFI-RECON: WIFISNIFF:<BEACON|DEAUTH|PROBE|RAW|MULTISSID|PMKID|SAE>[:<secs>], WIFIHARVEST[:<secs>], WIFIPMKID[:<secs>], WIFISIGMON, WIFIPACKETCOUNT, WIFIWARDRIVE, WIFIPCAP, WIFIPINGSCAN, WIFIARPSCAN, WIFIMACTRACK");
    Serial.println("WIFI-MAC: WIFIMAC:GET|RAND|CLONE:<mac>|CLONEAP|RESET");
    Serial.println("WIFI-ATTACK (needs SETTINGS:ATTACKS:ON): WIFIATTACK:DEAUTH[:<mac>], WIFIATTACK:BEACON:<ssids>, WIFIATTACK:PROBE, WIFIATTACK:RICKROLL, WIFIATTACK:CSA, ...");
    Serial.println("BLE: BLEINIT, BLESCAN, BLECONN:<mac>, BLESTATUS, BLEDISC, BLETAGSCAN:<type>, BLESPAM:<type> (attacks)");
    Serial.println("GPS: GPSINIT, GPS:FIX|SAT|LAT|LON|ALT|DATE, GPSTRACK, GPSPOI:START|MARK|END");
    Serial.println("IR: IRSEND:<proto:hex[:bits]>, IRRECV, IRTVBGONE   SUBGHZ: SUBGHZINIT, SUBGHZFREQ:<mhz>, SUBGHZRX, SUBGHZTX:<hex>");
    Serial.println("RFID: RFIDINIT, RFIDSCAN, RFIDREAD:<blk>, RFIDWRITE:<blk:hex>");
    Serial.println("PORTAL: WIFIFOXPORTAL:*   HTTP: HTTP*   LAB/CSI/DISCORD/PANDORA: see the web UI");
    Serial.println("HELPDONE");
    return;
  }

  if (FoxSettings::handleSettingsCommand(line, out)) return;
  if (FoxBle::handleCommand(line, out)) return;
  if (FoxBleAttack::handleCommand(line, out)) return;
  if (FoxBleTags::handleCommand(line, out)) return;
  if (FoxWifiRecon::handleCommand(line, out)) return;
  if (FoxWifiAttack::handleCommand(line, out)) return;
  if (FoxHttp::handleCommand(line, out)) return;
  if (FoxScript::handleCommand(line, out)) return;
  if (FoxRfid::handleCommand(line, out)) return;
  if (FoxSubGhz::handleCommand(line, out)) return;
  if (FoxIr::handleCommand(line, out)) return;
  if (FoxGps::handleCommand(line, out)) return;
  if (FoxPortal::handleCommand(line, out)) return;
  if (FoxDiscord::handleCommand(line, out)) return;
  if (FoxCsi::handleCommand(line, out)) return;
  if (FoxGemini::handleCommand(line, out)) return;
  if (FoxLab::handleCommand(line, out)) return;
  // Pandora D-605 ESP32-emulator bridge. "pandora" is a MODAL command: on the
  // physical UART it takes UART0 into the binary Pandora protocol and blocks
  // until the companion disconnects (see pandora.cpp). On the HTTP/WS path it
  // just reports that it is UART-only. Placed last: it is a unique command with
  // no precedence interaction with the subsystems above.
  if (FoxPandora::handleCommand(line, out)) return;

  if (line.length() > 0) {
    Serial.print("ECHO:");
    Serial.println(line);
  }
#undef Serial
#pragma pop_macro("Serial")
}

}  // namespace FoxDispatch
