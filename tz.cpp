#include "tz.h"
#include "config.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>

namespace {
Preferences tzPrefs;
int offsetMinutes = 0;
bool offsetKnown = false;
bool triedPrefsLoad = false;

bool jsonValueAt(const String& json, const char* key, int* pos) {
  int i = json.indexOf(key);
  if (i < 0) return false;
  i = json.indexOf(':', i + strlen(key));
  if (i < 0) return false;
  i++;
  while (i < (int)json.length() && (json[i] == ' ' || json[i] == '\t')) i++;
  *pos = i;
  return i < (int)json.length();
}

bool parseOffsetSeconds(const String& json, int* outMinutes) {
  int i;
  if (!jsonValueAt(json, "\"offset\"", &i)) return false;
  if (!isDigit(json[i]) && json[i] != '-') return false;
  *outMinutes = (int)(json.substring(i).toInt() / 60);
  return true;
}

bool parseUtcOffset(const String& json, int* outMinutes) {
  int i;
  if (!jsonValueAt(json, "\"utc_offset\"", &i) || json[i] != '"') return false;
  i++;
  if (i >= (int)json.length()) return false;
  bool neg = (json[i] == '-');
  if (json[i] == '+' || json[i] == '-') i++;
  if (i + 4 >= (int)json.length()) return false;
  if (!isDigit(json[i]) || !isDigit(json[i + 1]) || !isDigit(json[i + 3]) || !isDigit(json[i + 4])) {
    return false;
  }
  int hh = (json[i] - '0') * 10 + (json[i + 1] - '0');
  int mm = (json[i + 3] - '0') * 10 + (json[i + 4] - '0');
  int total = hh * 60 + mm;
  *outMinutes = neg ? -total : total;
  return true;
}

bool fetchOffset(const char* url, bool (*parse)(const String&, int*), int* outMinutes) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(5000);
  if (!http.begin(client, url)) return false;
  bool ok = false;
  if (http.GET() == 200) {
    ok = parse(http.getString(), outMinutes) && *outMinutes >= -14 * 60 && *outMinutes <= 14 * 60;
  }
  http.end();
  return ok;
}

void loadFromPrefsIfNeeded() {
  if (triedPrefsLoad) return;
  triedPrefsLoad = true;
  tzPrefs.begin("foxtz", true);
  if (tzPrefs.isKey("offset")) {
    offsetMinutes = tzPrefs.getInt("offset", 0);
    offsetKnown = true;
  }
  tzPrefs.end();
}
}

namespace FoxTz {
void refreshOffset() {
  if (WiFi.status() != WL_CONNECTED) return;

  int minutes;
  if (!fetchOffset(TZ_OFFSET_URL, parseOffsetSeconds, &minutes) &&
      !fetchOffset(TZ_OFFSET_FALLBACK_URL, parseUtcOffset, &minutes)) {
    return;
  }
  offsetMinutes = minutes;
  offsetKnown = true;
  triedPrefsLoad = true;
  tzPrefs.begin("foxtz", false);
  tzPrefs.putInt("offset", minutes);
  tzPrefs.end();
}

bool hasOffset() {
  loadFromPrefsIfNeeded();
  return offsetKnown;
}

int getOffsetMinutes() {
  loadFromPrefsIfNeeded();
  return offsetMinutes;
}
}
