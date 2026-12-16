// Radio settings for boards side by side, see radio_cfg.h.
#include "radio_cfg.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include <NimBLEDevice.h>
#include "cJSON.h"
#include "netcfg.h"

static const int8_t BLE_DEFAULT = 0, BLE_MIN = -12, BLE_MAX = 9;
static const uint8_t WIFI_DEFAULT_Q = 60, WIFI_MIN_Q = 32, WIFI_MAX_Q = 80;  // 15, 8 and 20 dBm

static bool loaded;
static int8_t bleDbm = BLE_DEFAULT;
static uint8_t wifiQ = WIFI_DEFAULT_Q, apChan = 0;
static String coex = "wifi";

static void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  if (!p.begin("radio", true)) return;  // never set: the defaults
  // isKey: a missing key logs an NVS error
  if (p.isKey("ble")) bleDbm = constrain((int)p.getChar("ble"), BLE_MIN, BLE_MAX);
  if (p.isKey("wifi")) wifiQ = constrain((int)p.getUChar("wifi"), WIFI_MIN_Q, WIFI_MAX_Q);
  if (p.isKey("chan")) apChan = p.getUChar("chan") <= 13 ? p.getUChar("chan") : 0;
  if (p.isKey("coex")) {
    String c = p.getString("coex");
    if (c == "wifi" || c == "balance" || c == "bt") coex = c;
  }
  p.end();
}

int8_t radio_ble_dbm() { load(); return bleDbm; }
uint8_t radio_wifi_qdbm() { load(); return wifiQ; }
const char *radio_coex() { load(); return coex.c_str(); }

uint8_t radio_ap_channel() {
  load();
  if (apChan) return apChan;
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_BT);
  static const uint8_t spread[3] = {1, 6, 11};  // the channels that do not overlap
  return spread[mac[5] % 3];
}

void radio_apply_wifi() {
  load();
  wifi_mode_t m = WIFI_MODE_NULL;
  if (esp_wifi_get_mode(&m) == ESP_OK && (m & WIFI_MODE_STA)) esp_wifi_set_max_tx_power(wifiQ);
}

static String json() {
  int8_t q = 0;
  esp_wifi_get_max_tx_power(&q);
  uint8_t ch = 0;
  wifi_second_chan_t second;
  if (esp_wifi_get_channel(&ch, &second) != ESP_OK) ch = 0;
  char b[260];
  snprintf(b, sizeof b, "{\"ble\":%d,\"wifi\":%.2f,\"chan\":%u,\"coex\":\"%s\",\"ap_chan\":%u,"
           "\"now\":{\"wifi\":%.2f,\"chan\":%u,\"coex\":\"%s\"}}",
           bleDbm, wifiQ / 4.0f, apChan, coex.c_str(), radio_ap_channel(), q / 4.0f, ch, net_coex_mode());
  return b;
}

String radio_command(const String &arg) {
  load();
  if (!arg.length()) return "ok " + json();
  const char *usage = "err usage: radio {\"ble\":-12..9,\"wifi\":8..20,\"chan\":0..13,\"coex\":\"wifi|balance|bt\"} (dBm; chan 0: from the address)";
  cJSON *j = cJSON_Parse(arg.c_str());
  if (!cJSON_IsObject(j)) { cJSON_Delete(j); return usage; }
  const cJSON *b = cJSON_GetObjectItemCaseSensitive(j, "ble");
  const cJSON *w = cJSON_GetObjectItemCaseSensitive(j, "wifi");
  const cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "chan");
  const cJSON *x = cJSON_GetObjectItemCaseSensitive(j, "coex");
  String nx = cJSON_IsString(x) ? x->valuestring : "";
  bool ok = (b || w || c || x) && (!x || nx == "wifi" || nx == "balance" || nx == "bt") && (!b || (cJSON_IsNumber(b) && b->valuedouble >= BLE_MIN && b->valuedouble <= BLE_MAX)) &&
            (!w || (cJSON_IsNumber(w) && w->valuedouble >= WIFI_MIN_Q / 4.0 && w->valuedouble <= WIFI_MAX_Q / 4.0)) &&
            (!c || (cJSON_IsNumber(c) && c->valuedouble >= 0 && c->valuedouble <= 13));
  int8_t nb = b ? (int8_t)lround(b->valuedouble) : bleDbm;
  uint8_t nw = w ? (uint8_t)lround(w->valuedouble * 4) : wifiQ;
  uint8_t nc = c ? (uint8_t)lround(c->valuedouble) : apChan;
  cJSON_Delete(j);
  if (!ok) return usage;
  Preferences p;
  if (!p.begin("radio", false)) return "err could not open NVS";
  bool saved = (!b || p.putChar("ble", nb)) && (!w || p.putUChar("wifi", nw)) && (!c || p.putUChar("chan", nc)) &&
               (!x || p.putString("coex", nx));
  p.end();
  if (!saved) return "err could not save";
  bool chanChanged = nc != apChan;
  bleDbm = nb;
  wifiQ = nw;
  apChan = nc;
  NimBLEDevice::setPower(bleDbm);
  radio_apply_wifi();
  if (x) {
    coex = nx;
    net_coex(coex);
  }
  String reply = "ok " + json();
  if (chanChanged) reply += " (the hotspot channel applies at the next restart)";
  return reply;
}
