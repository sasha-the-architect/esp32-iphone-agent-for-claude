// The click guard's setting and log line, see guard_cfg.h. Everything here runs in loop().
#include "guard_cfg.h"
#include <Preferences.h>
#include "fleet_link.h"
#include "logbuf.h"
#include "src/hid/click_guard.h"

static const int GUARD_DEFAULT = CLICK_GUARD_LOG;  // watch first: nothing is held back until someone says so

static bool loaded;
static int mode = GUARD_DEFAULT;
static click_guard guard;

static void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  if (!p.begin("guard", true)) return;  // never set: the default
  int m = p.isKey("mode") ? click_guard_mode_parse(p.getString("mode").c_str()) : -1;  // isKey: a missing key logs an NVS error
  if (m >= 0) mode = m;
  p.end();
}

String guard_command(const String &arg) {
  load();
  if (!arg.length()) return String("ok ") + click_guard_mode_name(mode);
  int m = click_guard_mode_parse(arg.c_str());
  if (m < 0) return "err usage: guard [off|log|on]";
  Preferences p;
  if (!p.begin("guard", false)) return "err could not open NVS";
  bool saved = p.putString("mode", click_guard_mode_name(m));
  p.end();
  if (!saved) return "err could not save";
  mode = m;
  return String("ok ") + click_guard_mode_name(mode);
}

void guard_app_log(const char *line) { click_guard_line(&guard, line, millis()); }

bool guard_blocks(const String &line) {
  if (!guard.armed && !guard.on_spot) return false;  // nearly always: every command the app sends comes by here
  load();
  // asked for the moves too, not only for `click` and `press`: they tell when the pointer has gone elsewhere
  int v = click_guard_command(&guard, line.c_str(), mode, fleet_run_going(), millis());
  if (v == CLICK_GUARD_PASS) return false;
  int sp = line.indexOf(' ');
  String cmd = sp < 0 ? line : line.substring(0, sp);
  board_log("guard: %s %s (%s)", v == CLICK_GUARD_BLOCK ? "blocked" : "would block", cmd.c_str(), guard.reason);
  return v == CLICK_GUARD_BLOCK;
}
