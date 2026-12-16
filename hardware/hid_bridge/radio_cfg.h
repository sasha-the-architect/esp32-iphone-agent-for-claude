#pragma once
// Radio settings for boards that sit side by side (a cluster in one enclosure), kept in NVS ("radio") and set with
// `radio` (USB console, the app, or the fleet server's console):
//   ble   Bluetooth TX power, dBm, -12..9 (default 0; was a fixed +9)
//   wifi  Wi-Fi TX power on the home network (station mode), dBm, 8..20 (default 15; was the chip's ~20). The
//         board's own hotspot stays at 5 dBm.
//   chan  the board's own hotspot channel, 1..13, or 0: picked from the board's address among 1, 6 and 11 (default).
//         A board on a home network uses that network's channel: the router picks it, not the board.
//   coex  how the one radio is shared between Wi-Fi and Bluetooth: "wifi" (default), "balance" or "bt"
// ble, wifi and coex take effect at once; chan the next time the hotspot starts.
#include <Arduino.h>

int8_t radio_ble_dbm();
uint8_t radio_wifi_qdbm();     // quarter dBm, for esp_wifi_set_max_tx_power
uint8_t radio_ap_channel();    // the channel the hotspot uses (0 resolved)
const char *radio_coex();      // the Wi-Fi/Bluetooth radio share at boot: "wifi" (default) | "balance" | "bt"
void radio_apply_wifi();       // station mode: set the TX power (after WiFi.begin)
String radio_command(const String &arg);  // `radio` shows, `radio {"ble":0,"wifi":15,"chan":0}` saves
