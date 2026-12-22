#pragma once
// The click guard (fleet link v14): during a fleet run, holds back the tap that ends Screen Mirroring. TikTok's
// "AirPlay" bar opens the list of AirPlay devices, and a tap on its "iPhone Speaker" row makes iOS tear the whole
// mirroring session down (PB5, 2026-12-21/22: all three losses during runs followed a tap at height 0.735). The app
// logs where a tap goes before it sends the click, and relays its log to the board, which does the clicking: so the
// board can know the tap before it happens. Pure C, no clock of its own, host tested in hardware/tests; guard_cfg.cpp
// has the setting and the log line, hid_bridge.ino asks it about the app's own commands only.
//
// The lines read, as the app writes them (ios Agent/Pointer.swift, Agent/TapText.swift; seen in PB5's logs):
//   tap (0.388, 0.735): pointer from -16 661 to 91 605     right before the click; fractions of the screen
//   step: tap "iPhone Speaker" -> at(x: 388, y: 735)       the aim, before the pointer moves; thousandths of the
//                                                          screen (that step's tap line read 0.388, 0.735)
//   tap again: one more press with a slide where ...       a tap that changed nothing, pressed again at the same place
//                                                          with no new tap line: seconds later, 18 s once (2026-12-21)
// The relay is best effort (10 lines a second, dropped while the link is busy), and anything not understood arms
// nothing: a doubt lets the click through.
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  CLICK_GUARD_Y_MIN = 725,  // the speaker row's height, thousandths of the screen: 735 in all three losses. Three
  CLICK_GUARD_Y_MAX = 745,  // harmless taps on the bar's arrow were at 760 (2026-12-21), so no wider than this
  CLICK_GUARD_SAME = 2,     // a tap line this close (thousandths) to the named step's place is that step's tap
  CLICK_GUARD_MS = 5000,    // armed this long: a tap follows its line at once; a later retry has a line of its own
  CLICK_GUARD_AWAY = 20,    // pointer units from the tap that make it another place (the screen is about 380 x 800
                            // of the relative mouse's); the slide of the app's press again is 3, or 16 with `abs`
  CLICK_GUARD_REASON = 40,
};

enum click_guard_mode { CLICK_GUARD_OFF, CLICK_GUARD_LOG, CLICK_GUARD_ON };
// PASS: do it, say nothing. WOULD: do it, log it (mode log). BLOCK: don't do it, answer "ok", log it (mode on).
enum click_guard_verdict { CLICK_GUARD_PASS, CLICK_GUARD_WOULD, CLICK_GUARD_BLOCK };

typedef struct {
  bool armed;
  uint32_t at;                      // when it was armed
  bool named;                       // armed by a step that names the row and says where it is
  int named_x, named_y;             // ... there (thousandths)
  bool on_spot;                     // the pointer is where a matching tap went, armed or not: "tap again" arms again
  int32_t dx, dy;                   // how far the app has moved it since
  bool placed;                      // the tap line said where that is in the app's units (`abs` uses the same)
  int32_t x, y;                     // ... there
  char reason[CLICK_GUARD_REASON];  // for the log line
} click_guard;

void click_guard_line(click_guard *g, const char *line, uint32_t now);  // one of the app's log lines
// Every command of the app's, in order (the whole line): its moves tell when the pointer has left the tap's place, so
// that a click elsewhere is not held back when its own tap line was dropped. run: a fleet run is going. Only `click` and `press` are ever held back: a
// `release` always goes through, so a button that is down for any reason comes up, and after a press that was held
// back it lifts a button that is up already, which does nothing.
int click_guard_command(click_guard *g, const char *line, int mode, bool run, uint32_t now);

int click_guard_mode_parse(const char *s);        // "off" | "log" | "on"; -1: none of them
const char *click_guard_mode_name(int mode);

#ifdef __cplusplus
}
#endif
