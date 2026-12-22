#pragma once
// The click guard on the board (src/hid/click_guard.h decides): its mode, kept in NVS ("guard"/"mode") and set with
// `guard` (USB console, the app, or the fleet server's console), and its log line.
//   off  nothing   log  do the click, log "guard: would block ..." (default)   on  hold it back, "guard: blocked ..."
#include <Arduino.h>

String guard_command(const String &arg);  // `guard` shows the mode, `guard off|log|on` saves it (at once)
void guard_app_log(const char *line);     // a `log` line from the app's Bluetooth link
// A command from the app's Bluetooth link: true when it must not run (answer "ok", as if it had).
bool guard_blocks(const String &line);
