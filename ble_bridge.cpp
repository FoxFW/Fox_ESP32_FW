#include "ble_bridge.h"
#include "config.h"

#if FOX_HAS_BLE

#include "keeloq_bf.h"
#include "fox_fiat_bf.h"
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <esp_bt.h>

#if !FOX_BLE_NIMBLE
#include <esp_gap_ble_api.h>
#endif

namespace {
BLEClient* bleClient = nullptr;
bool bleInitialized = false;
BLERemoteService* remoteService = nullptr;
BLERemoteCharacteristic* writeChar = nullptr;
BLERemoteCharacteristic* notifyChar = nullptr;

// NOT SINK-REDIRECTED: ScanCallback::onResult below runs during the
// synchronous scan->start() call inside BLESCAN, but stays hardcoded to
// Serial rather than threading `out` through the callback class - it's
// also reused by FoxBle::scriptScan() (called from the Fox scripting
// engine, not from handleCommand at all), so a BLESCAN issued over
// HTTP/WS gets a [SCANDONE]-equivalent reply but the found-device list
// itself still only appears on the physical UART. notifyCallback is a
// genuine async BLE-notification callback (fires whenever the connected
// peripheral sends one, independent of any handleCommand() call) and is
// excluded from `out` for the same reason as fox_rpc_bridge's unsolicited
// pushes.
const char* addressTypeLabel(uint8_t type) {
  switch (type) {
    case 0: return "PUBLIC";
    case 1: return "RANDOM";
    case 2: return "RPA_PUBLIC";
    case 3: return "RPA_RANDOM";
    default: return "UNKNOWN";
  }
}

class ScanCallback : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice device) {
    Serial.print("FOUND:");
    Serial.print(device.getAddress().toString().c_str());
    Serial.print(" type:");
    Serial.print(addressTypeLabel(device.getAddressType()));
    Serial.print("(");
    Serial.print(device.getAddressType());
    Serial.print(") rssi:");
    Serial.print(device.getRSSI());
    Serial.print(" name:");
    Serial.println(device.haveName() ? device.getName().c_str() : "");
  }
};
ScanCallback scanCallback;

void printHex(const uint8_t* data, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if (data[i] < 0x10) Serial.print('0');
    Serial.print(data[i], HEX);
  }
}

bool hexCharToNibble(char c, uint8_t* out) {
  if (c >= '0' && c <= '9') { *out = (uint8_t)(c - '0'); return true; }
  if (c >= 'a' && c <= 'f') { *out = (uint8_t)(c - 'a' + 10); return true; }
  if (c >= 'A' && c <= 'F') { *out = (uint8_t)(c - 'A' + 10); return true; }
  return false;
}

bool hexToBytes(const String& hex, uint8_t* out, size_t outCapacity, size_t* outLength) {
  size_t len = hex.length();
  if (len == 0 || len % 2 != 0) return false;
  size_t byteCount = len / 2;
  if (byteCount > outCapacity) return false;

  for (size_t i = 0; i < byteCount; i++) {
    uint8_t high, low;
    if (!hexCharToNibble(hex[i * 2], &high)) return false;
    if (!hexCharToNibble(hex[i * 2 + 1], &low)) return false;
    out[i] = (uint8_t)((high << 4) | low);
  }
  *outLength = byteCount;
  return true;
}

void notifyCallback(BLERemoteCharacteristic* characteristic, uint8_t* data, size_t length, bool isNotify) {
  if (FoxKeeloqBf::onBleData(data, length)) return;
  if (FoxFiatBf::onBleData(data, length)) return;
  Serial.print("NOTIFY:");
  printHex(data, length);
  Serial.println();
}
}

namespace FoxBle {
bool isConnected() {
  return bleClient != nullptr && bleClient->isConnected();
}

bool ensureInitialized() {
  if (!bleInitialized) {
    bleInitialized = BLEDevice::init("FoxESP32");
    if (bleInitialized) {
#if FOX_BLE_NIMBLE
      BLEDevice::setPower(ESP_PWR_LVL_P9, ESP_BLE_PWR_TYPE_DEFAULT);
      BLEDevice::setPower(ESP_PWR_LVL_P9, ESP_BLE_PWR_TYPE_ADV);
      BLEDevice::setPower(ESP_PWR_LVL_P9, ESP_BLE_PWR_TYPE_SCAN);
#else
      esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P9);
      esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P9);
      esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_SCAN, ESP_PWR_LVL_P9);
#endif
    }
  }
  return bleInitialized;
}

bool writeHex(const String& hex) {
  if (writeChar == nullptr) return false;

  uint8_t buffer[HEX_BUFFER_MAX];
  size_t length = 0;
  if (!hexToBytes(hex, buffer, sizeof(buffer), &length)) return false;

  writeChar->writeValue(buffer, length, false);
  return true;
}

bool writeRaw(const uint8_t* buf, size_t len) {
  if (writeChar == nullptr) return false;
  writeChar->writeValue((uint8_t*)buf, len, false);
  return true;
}

void scriptScan() {
  if (!bleInitialized) return;
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&scanCallback);
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  scan->start(BLE_SCAN_SECONDS, false);
  scan->clearResults();
}

bool handleCommand(const String& line, Print& out) {
#pragma push_macro("Serial")
#undef Serial
#define Serial out
  if (line == "BLEINIT") {
    ensureInitialized();
    Serial.println(bleInitialized ? "OK" : "ERROR");
    return true;
  }

  if (line == "BLESCAN") {
    if (!bleInitialized) {
      Serial.println("ERROR");
      return true;
    }
    BLEScan* scan = BLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&scanCallback);
    scan->setActiveScan(true);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->start(BLE_SCAN_SECONDS, false);
    scan->clearResults();
    Serial.println("SCANDONE");
    return true;
  }

  if (line.startsWith("BLECONN:")) {
    if (!bleInitialized) {
      Serial.println("ERROR");
      return true;
    }

    String mac = line.substring(8);
    mac.trim();

    if (bleClient == nullptr) {
      bleClient = BLEDevice::createClient();
    }
    if (bleClient->isConnected()) {
      bleClient->disconnect();
    }
    remoteService = nullptr;
    writeChar = nullptr;
    notifyChar = nullptr;

#if FOX_BLE_NIMBLE
    BLEAddress addressPublic(mac.c_str(), BLE_ADDR_PUBLIC);
    bleClient->connect(addressPublic);
    if (!bleClient->isConnected()) {
      BLEAddress addressRandom(mac.c_str(), BLE_ADDR_RANDOM);
      bleClient->connect(addressRandom);
    }
#else
    BLEAddress address(mac.c_str());
    bleClient->connect(address, BLE_ADDR_TYPE_PUBLIC);
    if (!bleClient->isConnected()) {
      bleClient->connect(address, BLE_ADDR_TYPE_RANDOM);
    }
#endif

    Serial.println(bleClient->isConnected() ? "OK" : "ERROR");
    return true;
  }

  if (line == "BLESTATUS") {
    Serial.println(isConnected() ? "CONNECTED" : "DISCONNECTED");
    return true;
  }

  if (line == "BLEDISC") {
    if (bleClient != nullptr && bleClient->isConnected()) {
      bleClient->disconnect();
    }
    remoteService = nullptr;
    writeChar = nullptr;
    notifyChar = nullptr;
    Serial.println("OK");
    return true;
  }

  if (line == "BLEDEINIT") {
    // Full BLE teardown that hands the host heap back (fixes the "BLE inited
    // once, held until reboot" leak). deinit(FALSE) deliberately: deinit(true)
    // calls esp_bt_controller_mem_release(), which is IRREVERSIBLE and makes a
    // later BLEINIT fail until a reboot. false disables+deinits the stack and
    // frees the re-initializable host RAM while keeping BLE able to re-init for
    // the next connect. Safe to call when BLE is not up (no-op + OK).
    if (bleInitialized) {
      if (bleClient != nullptr && bleClient->isConnected()) {
        bleClient->disconnect();
      }
      remoteService = nullptr;
      writeChar = nullptr;
      notifyChar = nullptr;
      bleClient = nullptr;
      BLEDevice::deinit(false);
      bleInitialized = false;
    }
    Serial.println("OK");
    return true;
  }

  if (line.startsWith("BLESVC:")) {
    if (bleClient == nullptr || !bleClient->isConnected()) {
      Serial.println("ERROR");
      return true;
    }
    String uuid = line.substring(7);
    uuid.trim();
    remoteService = bleClient->getService(uuid.c_str());
    Serial.println(remoteService != nullptr ? "OK" : "ERROR");
    return true;
  }

  if (line.startsWith("BLECHAR:")) {
    if (remoteService == nullptr) {
      Serial.println("ERROR");
      return true;
    }
    String rest = line.substring(8);
    int comma = rest.indexOf(',');
    if (comma < 0) {
      Serial.println("ERROR");
      return true;
    }
    String writeUuid = rest.substring(0, comma);
    String notifyUuid = rest.substring(comma + 1);
    writeUuid.trim();
    notifyUuid.trim();

    writeChar = remoteService->getCharacteristic(writeUuid.c_str());
    notifyChar = remoteService->getCharacteristic(notifyUuid.c_str());

    if (writeChar == nullptr || notifyChar == nullptr) {
      Serial.println("ERROR");
      return true;
    }

    if (notifyChar->canNotify()) {
      notifyChar->registerForNotify(notifyCallback);
    }

    Serial.println("OK");
    return true;
  }

  if (line.startsWith("BLEWRITE:")) {
    if (writeChar == nullptr) {
      Serial.println("ERROR");
      return true;
    }
    String hex = line.substring(9);
    hex.trim();

    if (!writeHex(hex)) {
      Serial.println("ERROR");
      return true;
    }

    Serial.println("OK");
    return true;
  }

  return false;
#undef Serial
#pragma pop_macro("Serial")
}
}

#else

namespace FoxBle {
bool isConnected() { return false; }
bool ensureInitialized() { return false; }
bool writeHex(const String&) { return false; }
void scriptScan() {}

bool handleCommand(const String& line, Print& out) {
#pragma push_macro("Serial")
#undef Serial
#define Serial out
  static const char* prefixes[] = {
    "BLEINIT", "BLESCAN", "BLECONN:", "BLESTATUS", "BLEDISC", "BLEDEINIT", "BLESVC:", "BLECHAR:", "BLEWRITE:"
  };
  for (auto p : prefixes) {
    if (line == p || line.startsWith(p)) {
      Serial.println("ERROR:Incompatible ESP32-S2 Module has no BLE");
      return true;
    }
  }
  return false;
#undef Serial
#pragma pop_macro("Serial")
}
}

#endif
