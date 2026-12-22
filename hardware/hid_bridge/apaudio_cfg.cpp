// The AirPlay audio setting, see apaudio_cfg.h.
#include "apaudio_cfg.h"
#include <Preferences.h>

#ifdef NO_AIRPLAY_AUDIO
static const bool AUDIO_DEFAULT = false;
#else
static const bool AUDIO_DEFAULT = true;
#endif

static bool loaded;
static bool now = AUDIO_DEFAULT, next = AUDIO_DEFAULT;  // this boot's, and the stored one

static void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  if (!p.begin("airplay", true)) return;  // never set: the default
  if (p.isKey("audio")) now = next = p.getBool("audio", AUDIO_DEFAULT);  // isKey: a missing key logs an NVS error
  p.end();
}

bool apaudio_on() { load(); return now; }

static String shown() {
  String s = next ? "ok on" : "ok off";
  if (next != now) s += String(" (now ") + (now ? "on" : "off") + ": restart the board to apply)";
  return s;
}

String apaudio_command(const String &arg) {
  load();
  if (!arg.length()) return shown();
  if (arg != "on" && arg != "off") return "err usage: apaudio [on|off]";
  bool want = arg == "on";
  Preferences p;
  if (!p.begin("airplay", false)) return "err could not open NVS";
  bool saved = p.putBool("audio", want);
  p.end();
  if (!saved) return "err could not save";
  next = want;
  return shown();
}
