// See click_guard.h.
#include "click_guard.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char SPEAKER[] = "iphone speaker";

static bool names_speaker(const char *s) {
  for (; *s; s++) {
    size_t i = 0;
    while (SPEAKER[i] && tolower((unsigned char)s[i]) == SPEAKER[i]) i++;  // stops at the end of s: 0 matches nothing
    if (!SPEAKER[i]) return true;
  }
  return false;
}

static bool skip(const char **p, const char *word) {
  size_t n = strlen(word);
  if (strncmp(*p, word, n)) return false;
  *p += n;
  return true;
}

// At most 4 digits: more is no place on a screen.
static bool digits(const char **p, int *out, int *count) {
  int v = 0, n = 0;
  for (; isdigit((unsigned char)**p) && n < 5; (*p)++, n++) v = v * 10 + (**p - '0');
  *out = v;
  *count = n;
  return n > 0 && n < 5;
}

// "0.735" -> 735. The app writes "%.3f", so anything but three decimals is not its line.
static bool fraction(const char **p, int *out) {
  int whole, part, n;
  bool minus = skip(p, "-");
  if (!digits(p, &whole, &n) || !skip(p, ".") || !digits(p, &part, &n) || n != 3) return false;
  *out = (whole * 1000 + part) * (minus ? -1 : 1);
  return true;
}

static bool number(const char **p, int *out) {
  int n;
  bool minus = skip(p, "-");
  if (!digits(p, out, &n)) return false;
  if (minus) *out = -*out;
  return true;
}

static bool in_band(int y) { return y >= CLICK_GUARD_Y_MIN && y <= CLICK_GUARD_Y_MAX; }
static bool near(int a, int b) { return a - b <= CLICK_GUARD_SAME && b - a <= CLICK_GUARD_SAME; }
static bool alive(const click_guard *g, uint32_t now) { return g->armed && now - g->at < CLICK_GUARD_MS; }

static void arm(click_guard *g, uint32_t now) {
  g->armed = true;
  g->at = now;
}

static void disarm(click_guard *g) { g->armed = g->on_spot = false; }

// The pointer is where the matching tap goes: from here on its moves count.
static void on_spot(click_guard *g) {
  g->on_spot = true;
  g->dx = g->dy = 0;
}

enum { UNITS_MAX = 32767 };  // across the screen with the absolute mouse; no move is longer

// "105 605", in the app's pointer units.
static bool units(const char *p, int32_t *x, int32_t *y) {
  char *end;
  long a = strtol(p, &end, 10);
  if (end == p || *end != ' ') return false;
  p = end + 1;
  long b = strtol(p, &end, 10);
  if (end == p || labs(a) > UNITS_MAX || labs(b) > UNITS_MAX) return false;
  *x = (int32_t)a;
  *y = (int32_t)b;
  return true;
}

static bool far_off(int32_t dx, int32_t dy) {
  return dx > CLICK_GUARD_AWAY || dx < -CLICK_GUARD_AWAY || dy > CLICK_GUARD_AWAY || dy < -CLICK_GUARD_AWAY;
}

// The reasons never contain the row's name: the board's log goes to the app, whose log comes back here, and a line
// with the name in it would arm the guard again.
static void line_tap(click_guard *g, const char *p, uint32_t now) {
  int x, y;
  bool ok = fraction(&p, &x) && skip(&p, ", ") && fraction(&p, &y) && skip(&p, "): pointer from ");
  bool named = ok && alive(g, now) && g->named && near(x, g->named_x) && near(y, g->named_y);
  disarm(g);
  if (!ok || !(named || in_band(y))) return;
  arm(g, now);
  on_spot(g);
  const char *to = strstr(p, " to ");
  g->placed = to && units(to + strlen(" to "), &g->x, &g->y);
  g->named = named;
  snprintf(g->reason, sizeof g->reason, "%s at %d %d of 1000", named ? "speaker row" : "tap", x, y);
}

void click_guard_line(click_guard *g, const char *line, uint32_t now) {
  const char *p = line;
  if (skip(&p, "tap (")) {
    line_tap(g, p, now);
    return;
  }
  if (skip(&p, "tap again: ")) {  // the reason is still the tap's
    if (g->on_spot && !far_off(g->dx, g->dy)) arm(g, now);
    return;
  }
  // Other gestures with a place of their own: the press after them is theirs, not the tap's.
  if (skip(&p, "long press (") || skip(&p, "press and drag (")) {
    disarm(g);
    return;
  }
  // "step 204: tap text=..." is the record of a step that is over: whatever is pressed next, it is not that tap.
  if (skip(&p, "step ") && isdigit((unsigned char)*p)) return;
  p = line;
  bool step = skip(&p, "step: tap ");
  int x = 0, y = 0;
  const char *at = NULL;
  if (step && skip(&p, "\"") && (at = strstr(p, "\" -> at(x: "))) at += strlen("\" -> at(x: ");
  bool placed = at && number(&at, &x) && skip(&at, ", y: ") && number(&at, &y) && skip(&at, ")");
  if (step && !placed) return;  // not found, or found twice: the app taps nothing
  if (names_speaker(line)) {
    arm(g, now);
    g->on_spot = false;  // the pointer has yet to go there
    g->named = placed;
    g->named_x = x;
    g->named_y = y;
    snprintf(g->reason, sizeof g->reason, "speaker row by name");
  } else if (placed) {  // a step that aims at something else
    disarm(g);
    if (!in_band(y)) return;
    arm(g, now);
    g->named = false;
    snprintf(g->reason, sizeof g->reason, "step at %d %d of 1000", x, y);
  }
}

static bool word_is(const char *line, const char *word) {
  size_t n = strlen(word);
  return !strncmp(line, word, n) && (!line[n] || line[n] == ' ');
}

// Where a command takes the pointer. Only once it is on the tap's spot: before that, moves are the way there. Moves
// add up and are judged at the next press, because the app finds its pointer with a `move 12 0` and back.
static void follow(click_guard *g, const char *line) {
  int32_t x = 0, y = 0;
  if (!g->on_spot) return;
  if (word_is(line, "home")) {
    disarm(g);
  } else if (word_is(line, "abs")) {
    if (!g->placed || !units(line + strlen("abs"), &x, &y)) {
      disarm(g);
      return;
    }
    g->dx = x - g->x;
    g->dy = y - g->y;
  } else if (word_is(line, "move") || word_is(line, "flick")) {
    if (!units(line + strcspn(line, " "), &x, &y)) {
      disarm(g);
      return;
    }
    g->dx += x;
    g->dy += y;
  }
}

int click_guard_command(click_guard *g, const char *line, int mode, bool run, uint32_t now) {
  bool button = word_is(line, "click") || word_is(line, "press");
  follow(g, line);
  if (button && g->on_spot && far_off(g->dx, g->dy)) disarm(g);  // pressed somewhere else
  if (!alive(g, now)) {
    g->armed = false;  // for good: the clock comes round after 49 days
    return CLICK_GUARD_PASS;
  }
  // A step's click whose tap line never came: the pointer is there now.
  if (button && !g->on_spot) {
    on_spot(g);
    g->placed = false;
  }
  if (!run || (mode != CLICK_GUARD_LOG && mode != CLICK_GUARD_ON)) return CLICK_GUARD_PASS;
  if (!button) return CLICK_GUARD_PASS;
  return mode == CLICK_GUARD_ON ? CLICK_GUARD_BLOCK : CLICK_GUARD_WOULD;  // still armed: the app may press again
}

static const char *const MODES[] = {"off", "log", "on"};

int click_guard_mode_parse(const char *s) {
  for (int i = 0; i < 3; i++) if (!strcmp(s, MODES[i])) return i;
  return -1;
}

const char *click_guard_mode_name(int mode) { return mode >= 0 && mode < 3 ? MODES[mode] : "?"; }
