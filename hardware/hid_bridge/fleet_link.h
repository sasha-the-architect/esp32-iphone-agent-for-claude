// Fleet link (docs/fleet-server.md): the board polls a dashboard server over the home Wi-Fi for commands and has
// the iOS app run the phone's saved intents (src/fleet/fleet.h). Default image only (USB+BLE HID), and only in
// Bluetooth input mode with a server set; otherwise the board behaves exactly as without it.
#pragma once
#include <Arduino.h>

void fleet_begin(const String &name);  // setup(): loads the settings, starts the HTTPS task; name for the server
// loop(): the app's link and pointer, timeouts, and the lines the board sends the app (`btn run <i>`, `btn stop`)
void fleet_poll(bool app, bool hid);
// On: a server is set and the board is in Bluetooth input mode. Then the board tells the app it takes `ui` and
// `picks` (status "board":"stopwatch","ui":1) and answers those lines here.
bool fleet_active();
// The dashboard answered a heartbeat since boot: a firmware update proved it can still be reached (and so updated
// again) and is confirmed (hid_bridge.ino, ota.h).
bool fleet_reached();
// `fleet` (show), `fleet {"url":"https://...","key":"..."}` (set), `fleet off` (forget): from the app's link, a
// paired computer or USB serial. The key is never shown.
String fleet_command(const String &arg);
// The app's lines for a StopWatch screen (`ui`, `picks`, `answer`, `answer+`, `voice`): true when handled (reply
// set). Only while fleet_active().
bool fleet_app_line(const String &cmd, const String &arg, String &reply);
// The app's `log <line>` (its redacted debug log): the newest 2 KB are kept while a fleet run goes, and a failed
// run's result carries them ("log"). Nothing is kept otherwise.
void fleet_app_log(const char *line);
// A dashboard intent runs on the phone now (src/fleet/fleet.h, fleet_running): the click guard works only then.
bool fleet_run_going();
// Nothing of a dashboard console command is left to do or to tell the server. `reboot` waits for it: a board that
// went away before the ack would leave the command open on the dashboard.
bool fleet_console_told();
