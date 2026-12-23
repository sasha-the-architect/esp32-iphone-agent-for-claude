// Fleet link state machine (fleet.h, docs/fleet-server.md). Pure C: host tested in hardware/tests.
#include "fleet.h"
#if !defined(ARDUINO) || defined(HID_DUAL)  // the default image only (fleet_link.cpp)
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "cJSON.h"

static bool after(uint32_t now, uint32_t at, uint32_t ms) { return (uint32_t)(now - at) >= ms; }

static void copy(char *out, size_t n, const char *s) {
  if (!n) return;
  snprintf(out, n, "%s", s ? s : "");
}

void fleet_init(fleet *f) {
  memset(f, 0, sizeof *f);
  sw_init(&f->sw);
}

void fleet_cut(const char *in, char *out, size_t bytes) {
  // Whole UTF-8 characters up to `bytes` (StopWatchUI.truncated in the app), so a long name matches its pick.
  size_t i = 0;
  while (in[i]) {
    size_t len = 1;
    unsigned char c = (unsigned char)in[i];
    if (c >= 0xF0) len = 4;
    else if (c >= 0xE0) len = 3;
    else if (c >= 0xC0) len = 2;
    if (i + len > bytes) break;
    size_t k = 0;
    while (k < len && in[i + k]) k++;
    if (k < len) break;  // a cut character at the end of the input
    i += len;
  }
  memcpy(out, in, i);
  out[i] = 0;
}

size_t fleet_json_str(char *out, size_t n, const char *s) {
  size_t o = 0;
#define PUT(c) do { if (o + 1 < n) out[o] = (c); o++; } while (0)
  PUT('"');
  for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
    if (*p == '"' || *p == '\\') { PUT('\\'); PUT((char)*p); }
    else if (*p == '\n') { PUT('\\'); PUT('n'); }
    else if (*p < 0x20) {
      char esc[8];
      snprintf(esc, sizeof esc, "\\u%04x", *p);
      for (char *e = esc; *e; e++) PUT(*e);
    } else PUT((char)*p);
  }
  PUT('"');
#undef PUT
  if (n) out[o < n ? o : n - 1] = 0;
  return o;
}

// ---- from the app ----

static void item_done(fleet *f, uint32_t now, bool ok, const char *error, const char *reason);

// Whether the app has been linked and idle without a break, and since when (FLEET_SETTLE_MS). Any moment it is gone,
// quiet or running starts the clock again.
static void watch_calm(fleet *f, uint32_t now) {
  if (!f->app || !sw_alive(&f->sw, now) || sw_running(&f->sw, now)) f->calm = false;
  else if (!f->calm) {
    f->calm = true;
    f->calm_at = now;
  }
}

static bool settled(const fleet *f, uint32_t now) { return f->calm && after(now, f->calm_at, FLEET_SETTLE_MS); }

void fleet_link(fleet *f, bool app, bool hid, uint32_t now) {
  if (f->app && !app) {  // the app went: what it told us is gone with it
    sw_init(&f->sw);
    f->picks_known = false;
  }
  f->app = app;
  f->hid = hid;
  watch_calm(f, now);
}

static bool active(const fleet *f) {
  return f->state == FLEET_WAIT_IDLE || f->state == FLEET_STARTING || f->state == FLEET_RUNNING;
}

static fleet_item *cur(fleet *f) { return &f->items[f->cur]; }

bool fleet_ui_line(fleet *f, const char *arg, uint32_t now) {
  sw_ui u;
  int r = sw_parse(arg, &u);
  if (r == SW_PARSE_BAD) return false;
  if (!sw_alive(&f->sw, now)) f->calm = false;  // it had gone quiet since the last line: a break, even between ticks
  sw_apply(&f->sw, &u, r == SW_PARSE_OFF, now);
  watch_calm(f, now);
  if (r == SW_PARSE_OFF) {
    if (f->state == FLEET_STARTING || f->state == FLEET_RUNNING) item_done(f, now, false, "the app stopped reporting the run (ui off)", "other");
    return true;
  }
  bool run = u.phase != SW_STANDBY || u.finished;
  if (f->state == FLEET_STARTING && run) {  // the run we asked for began
    f->state = FLEET_RUNNING;
    f->at = now;
    cur(f)->state = FLEET_ITEM_RUNNING;
    cur(f)->started_at = now;
    f->answer[0] = 0;
    f->report = true;
  }
  if (f->state != FLEET_RUNNING) return true;
  if (u.phase == SW_HELP && !u.finished && !cur(f)->help) {  // waits for someone at the phone
    cur(f)->help = true;
    f->report = true;
  }
  if (u.step > 0 || u.limit > 0) {  // how far it got, for the result (the finish line repeats the last step)
    cur(f)->step = u.step;
    cur(f)->limit = u.limit;
  }
  if (u.finished) {
    if (u.elapsed >= 0) cur(f)->seconds = (uint32_t)u.elapsed;
    // The finish line's mood is the run's outcome (the app's Outcome.mood, ios/IPhoneAgent/Agent/StepText.swift):
    // done success, failed failure, stopped idle. A run stopped on the phone (its Stop, the StopWatch gesture, a
    // cancelled start: "Stopped") is not a success: the intent did not do its work. Its text is the last step's, so
    // the error is ours. A failure's text is the app's own reason (the failed step's words, or the start's error).
    // The reason code is the app's (`r`) when it sent one; "ok" is not a reason for a run that did not end ok.
    const char *code = u.reason[0] && strcmp(u.reason, "ok") ? u.reason : NULL;
    if (u.mood == SW_FAILURE) item_done(f, now, false, u.text[0] ? u.text : "the app reported the task failed", code ? code : "other");
    else if (u.mood == SW_IDLE) item_done(f, now, false, "stopped on the phone", code ? code : "stopped");
    else item_done(f, now, true, NULL, NULL);
  }
  return true;
}

int fleet_picks_line(fleet *f, const char *arg) {
  int n = sw_picks_line(&f->sw, arg);
  if (n >= 0) f->picks_known = true;
  return n;
}

void fleet_answer_line(fleet *f, const char *arg, bool more) {
  if (f->state == FLEET_NONE || f->state == FLEET_DONE) return;
  size_t have = more ? strlen(f->answer) : 0;
  if (!more) f->answer[0] = 0;
  if (have < sizeof f->answer - 1) snprintf(f->answer + have, sizeof f->answer - have, "%s", arg);
  // A cut answer ends on a whole UTF-8 character, never half of one.
  size_t n = strlen(f->answer), i = n;
  while (i > 0 && ((unsigned char)f->answer[i - 1] & 0xC0) == 0x80) i--;
  if (i > 0) {
    unsigned char b = (unsigned char)f->answer[i - 1];
    size_t want = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
    if (n - (i - 1) < want) f->answer[i - 1] = 0;
  }
}

void fleet_log_line(fleet *f, const char *line) {
  // Only a run command's lines, to its last report: the 2.5 s after the finish too, where the app logs why it ended.
  if (f->kind != FLEET_CMD_RUN || !f->n || !(active(f) || f->state == FLEET_ANSWER)) return;
  char one[FLEET_LOG_LINE + 1];
  fleet_cut(line, one, FLEET_LOG_LINE);
  for (char *p = one; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';  // one line each: the tail is cut at '\n'
  size_t len = strlen(one);
  if (!len) return;
  size_t drop = 0;  // the oldest whole lines go until this one fits
  while (f->log_len - drop + len + 1 > FLEET_LOG_MAX) {
    const char *nl = memchr(f->log + drop, '\n', f->log_len - drop);
    drop = nl ? (size_t)(nl - f->log) + 1 : f->log_len;
  }
  if (drop) memmove(f->log, f->log + drop, f->log_len - drop);
  f->log_len -= drop;
  memcpy(f->log + f->log_len, one, len);
  f->log_len += len;
  f->log[f->log_len++] = '\n';
  f->log[f->log_len] = 0;
}

// ---- state ----

bool fleet_busy(const fleet *f) { return f->state != FLEET_NONE; }
bool fleet_running(const fleet *f) { return f->kind == FLEET_CMD_RUN && f->state == FLEET_RUNNING; }

bool fleet_ready(const fleet *f, uint32_t now, const char **why) {
  const char *w = NULL;
  if (!f->app) w = "the iOS app is not connected to the board";
  else if (!sw_alive(&f->sw, now)) w = "the iOS app sends no run state (is the board in Bluetooth input mode, and the app open?)";
  else if (!f->hid) w = "the phone's Bluetooth pointer is not connected";
  else if (!f->picks_known) w = "the app has not sent its quick intents yet";
  else if (fleet_busy(f)) w = "busy with a command";
  else if (sw_running(&f->sw, now)) w = "the phone is running a task";
  if (why) *why = w ? w : "";
  return !w;
}

int fleet_find_pick(const fleet *f, const char *name) {
  char want[SW_PICK_MAX + 1];
  fleet_cut(name, want, SW_PICK_MAX);
  int found = -1, count = 0;
  for (int i = 0; i < f->sw.ui.npicks; i++)
    if (!strcmp(f->sw.ui.picks[i], want)) { found = i; count++; }
  if (!count) {
    for (int i = 0; i < f->sw.ui.npicks; i++) {
      const char *a = f->sw.ui.picks[i], *b = want;
      while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
      if (!*a && !*b) { found = i; count++; }
    }
  }
  return count > 1 ? -2 : found;
}

// ---- commands ----

static uint8_t kind_of(const char *type) {
  if (!strcmp(type, "run_intent") || !strcmp(type, "run_intents")) return FLEET_CMD_RUN;
  if (!strcmp(type, "stop")) return FLEET_CMD_STOP;
  if (!strcmp(type, "board")) return FLEET_CMD_BOARD;
  if (!strcmp(type, "snap")) return FLEET_CMD_SNAP;
  if (!strcmp(type, "ota")) return FLEET_CMD_OTA;
  return FLEET_CMD_UNKNOWN;
}

static void add_name(fleet_cmd *c, const char *s) {
  if (!s || !*s || c->n >= FLEET_ITEMS) return;
  fleet_cut(s, c->names[c->n++], SW_PICK_MAX);
}

static void add_line(fleet_cmd *c, const char *s) {
  while (*s == ' ' || *s == '\t') s++;
  size_t len = strlen(s);
  while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) len--;
  if (!len) return;
  if (len > FLEET_LINE_MAX || c->nlines >= FLEET_LINES) { c->line_too_long = true; return; }
  memcpy(c->lines[c->nlines], s, len);
  c->lines[c->nlines++][len] = 0;
}

bool fleet_parse_command(const char *json, fleet_cmd *out) {
  memset(out, 0, sizeof *out);
  out->stop_on_failure = true;
  out->timeout_s = FLEET_TIMEOUT_DEFAULT_S;
  cJSON *root = cJSON_Parse(json);
  if (!root) return false;
  const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
  if (!cJSON_IsString(id) || !id->valuestring[0] || strlen(id->valuestring) > FLEET_ID_MAX) {
    cJSON_Delete(root);
    return false;
  }
  copy(out->id, sizeof out->id, id->valuestring);
  const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "command_type");
  copy(out->type, sizeof out->type, cJSON_IsString(type) ? type->valuestring : "");
  out->kind = kind_of(out->type);
  const cJSON *p = cJSON_GetObjectItemCaseSensitive(root, "payload");
  if (cJSON_IsString(p)) {  // a payload the server left as a JSON string
    cJSON *inner = cJSON_Parse(p->valuestring);
    if (inner) {
      cJSON_ReplaceItemInObjectCaseSensitive(root, "payload", inner);
      p = inner;
    }
  }
  if (cJSON_IsObject(p)) {
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(p, "name");
    if (cJSON_IsString(name)) add_name(out, name->valuestring);
    const cJSON *names = cJSON_GetObjectItemCaseSensitive(p, "names");
    const cJSON *n;
    cJSON_ArrayForEach(n, names) if (cJSON_IsString(n)) add_name(out, n->valuestring);
    const cJSON *sof = cJSON_GetObjectItemCaseSensitive(p, "stop_on_failure");
    if (cJSON_IsBool(sof)) out->stop_on_failure = cJSON_IsTrue(sof);
    if (out->kind == FLEET_CMD_BOARD) {
      out->gap_ms = FLEET_LINE_GAP_MS;
      const cJSON *line = cJSON_GetObjectItemCaseSensitive(p, "line");
      const cJSON *lines = cJSON_GetObjectItemCaseSensitive(p, "lines");
      const cJSON *one;
      if (cJSON_IsString(line)) add_line(out, line->valuestring);
      cJSON_ArrayForEach(one, lines) if (cJSON_IsString(one)) add_line(out, one->valuestring);
      const cJSON *gap = cJSON_GetObjectItemCaseSensitive(p, "gap_ms");
      if (cJSON_IsNumber(gap) && gap->valuedouble >= 0)
        out->gap_ms = gap->valuedouble > FLEET_LINE_GAP_MAX_MS ? FLEET_LINE_GAP_MAX_MS : (uint32_t)gap->valuedouble;
    }
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(p, "timeout_s");
    if (cJSON_IsNumber(t) && t->valuedouble > 0)
      out->timeout_s = t->valuedouble < 10 ? 10 : t->valuedouble > FLEET_TIMEOUT_MAX_S ? FLEET_TIMEOUT_MAX_S : (uint32_t)t->valuedouble;
  }
  cJSON_Delete(root);
  return true;
}

bool fleet_start(fleet *f, const fleet_cmd *c, uint32_t now, char *err, size_t n) {
  if (fleet_busy(f)) { copy(err, n, "busy with another command"); return false; }
  if (c->kind == FLEET_CMD_UNKNOWN || c->kind == FLEET_CMD_SNAP || c->kind == FLEET_CMD_OTA) {
    snprintf(err, n, "unsupported command_type '%s': this board runs run_intent, run_intents, stop, board, snap and ota",
             c->type);
    return false;
  }
  memset(f->items, 0, sizeof f->items);
  copy(f->cmd_id, sizeof f->cmd_id, c->id);
  f->answer[0] = 0;
  f->cancel = false;
  f->cur = 0;
  f->at = now;
  f->kind = c->kind;
  if (c->kind == FLEET_CMD_BOARD) {
    if (c->line_too_long) {
      snprintf(err, n, "at most %d lines of at most %d characters", FLEET_LINES, FLEET_LINE_MAX);
      return false;
    }
    if (!c->nlines) { copy(err, n, "no line in the payload (line, or lines for several)"); return false; }
    memcpy(f->lines, c->lines, sizeof f->lines);
    f->nlines = c->nlines;
    f->line_cur = 0;
    f->line_out = false;
    f->gap_ms = c->gap_ms;
    f->next_at = now;
    f->console_err = false;
    f->console_len = 0;
    f->console_out[0] = 0;
    f->n = 0;
    f->state = FLEET_CONSOLE;
    f->report = false;
    return true;
  }
  if (c->kind == FLEET_CMD_STOP) {
    f->send_stop = f->app && sw_running(&f->sw, now);
    f->n = 0;
    f->state = FLEET_DONE;
    f->report = true;
    return true;
  }
  if (!c->n) { copy(err, n, "no intent name in the payload (name, or names for a series)"); return false; }
  f->n = c->n;
  for (int i = 0; i < c->n; i++) copy(f->items[i].name, sizeof f->items[i].name, c->names[i]);
  f->stop_on_failure = c->stop_on_failure;
  f->timeout_ms = c->timeout_s * 1000u;
  // The last command (a timed-out run's `btn stop`, a stop) may have left the app wrapping up: settle first then too.
  f->settle = f->ended && !after(now, f->ended_at, FLEET_SETTLE_MS);
  f->log_len = 0;  // the app's log of this command only
  f->log[0] = 0;
  f->state = FLEET_WAIT_IDLE;
  f->report = false;
  return true;
}

void fleet_cancel(fleet *f) {
  if (active(f) || f->state == FLEET_CONSOLE) f->cancel = true;
}

// The current intent is over: on to the next one, or the job ends.
static void item_done(fleet *f, uint32_t now, bool ok, const char *error, const char *reason) {
  fleet_item *it = cur(f);
  if (it->state == FLEET_ITEM_RUNNING && !it->seconds) it->seconds = (now - it->started_at) / 1000;
  it->state = ok ? FLEET_OK : FLEET_FAILED;
  if (error) copy(it->error, sizeof it->error, error);
  copy(it->reason, sizeof it->reason, ok ? "" : reason && *reason ? reason : "other");
  f->report = true;
  bool stop = !ok && f->stop_on_failure;
  if (f->cur + 1 < f->n && !stop) {
    f->cur++;
    f->state = FLEET_WAIT_IDLE;
    f->at = now;
    return;
  }
  for (int i = f->cur + 1; i < f->n; i++) {
    f->items[i].state = FLEET_SKIPPED;
    copy(f->items[i].error, sizeof f->items[i].error, "skipped: an earlier intent failed");
  }
  f->state = FLEET_ANSWER;  // the last `answer` lines come right after the finish
  f->at = now;
}

static void end_all(fleet *f, uint32_t now, const char *why, const char *reason) {
  // Everything left fails or is skipped with one reason (cancelled, the app gone).
  for (int i = f->cur; i < f->n; i++) {
    fleet_item *it = &f->items[i];
    if (it->state == FLEET_ITEM_RUNNING && !it->seconds) it->seconds = (now - it->started_at) / 1000;
    it->state = i == f->cur ? FLEET_FAILED : FLEET_SKIPPED;
    copy(it->error, sizeof it->error, why);
    copy(it->reason, sizeof it->reason, reason);
  }
  f->state = FLEET_DONE;
  f->report = true;
}

static bool say(char *out, size_t n, const char *line) {
  copy(out, n, line);
  return true;
}

// The current intent's pick, by name, as the app offers it now; -1: it failed (not offered, or more than one).
static int pick_or_fail(fleet *f, uint32_t now) {
  fleet_item *it = cur(f);
  char why[FLEET_ERR_MAX + 1];
  int i = fleet_find_pick(f, it->name);
  if (i >= 0) return i;
  int o = snprintf(why, sizeof why, i == -2 ? "more than one quick intent is named '%s'" :
                   "'%s' is not among the app's quick intents (its 5 newest):", it->name);
  for (int k = 0; i == -1 && k < f->sw.ui.npicks && o < (int)sizeof why; k++)
    o += snprintf(why + o, sizeof why - o, "%s '%s'", k ? "," : "", f->sw.ui.picks[k]);
  item_done(f, now, false, why, i == -1 ? "not_offered" : "other");
  return -1;
}

bool fleet_tick(fleet *f, uint32_t now, char *out, size_t n) {
  watch_calm(f, now);
  if (f->send_stop) {
    f->send_stop = false;
    return say(out, n, "btn stop");
  }
  if (f->state == FLEET_CONSOLE && f->cancel && !f->line_out) {
    f->state = FLEET_DONE;
    f->report = true;
    return false;
  }
  if (!active(f)) {
    if (f->state == FLEET_ANSWER && after(now, f->at, FLEET_ANSWER_MS)) {
      f->state = FLEET_DONE;
      f->report = true;
    }
    return false;
  }
  bool running = f->state == FLEET_STARTING || f->state == FLEET_RUNNING;
  if (f->cancel) {
    end_all(f, now, "cancelled from the dashboard", "cancelled");
    return running ? say(out, n, "btn stop") : false;
  }
  if (!f->app) {
    end_all(f, now, "the iOS app's Bluetooth link to the board dropped", "other");
    return false;
  }
  fleet_item *it = cur(f);
  char why[FLEET_ERR_MAX + 1];
  switch (f->state) {
    case FLEET_WAIT_IDLE: {
      if (!f->hid) { item_done(f, now, false, "the phone's Bluetooth pointer is not connected", "other"); return false; }
      if (f->cur > 0 && !after(now, f->at, FLEET_GAP_MS)) return false;
      // f->at is when this wait began: FLEET_IDLE_WAIT_MS bounds all of it, the settle included.
      bool unsettled = (f->cur > 0 || f->settle) && !settled(f, now);
      if (!sw_alive(&f->sw, now) || sw_running(&f->sw, now) || unsettled) {
        if (after(now, f->at, FLEET_IDLE_WAIT_MS))
          item_done(f, now, false, sw_alive(&f->sw, now) ? "the phone stayed busy with another task" : "the iOS app sends no run state", "other");
        return false;
      }
      int i = pick_or_fail(f, now);
      if (i < 0) return false;
      f->state = FLEET_STARTING;
      f->at = now;
      f->resent = false;
      snprintf(out, n, "btn run %d", i);
      return true;
    }
    case FLEET_STARTING:
      if (after(now, f->at, FLEET_START_MS)) {
        item_done(f, now, false, "the app did not start it (it needs Screen Mirroring, a calibrated pointer and an AI "
                                 "model set up, and nothing else running)", "other");
        return false;
      }
      // The app can let a press go while it still wraps up the last run: press once more. Any run line moves the job to
      // FLEET_RUNNING, so here the app has not run anything since the press; and it must be idle now, since the app
      // runs one task at a time.
      if (!f->resent && after(now, f->at, FLEET_START_RETRY_MS) && sw_alive(&f->sw, now) && !sw_running(&f->sw, now)) {
        int i = pick_or_fail(f, now);
        if (i < 0) return false;
        f->resent = true;
        snprintf(out, n, "btn run %d", i);
        return true;
      }
      return false;
    case FLEET_RUNNING:
      // The app said idle, and only idle, for FLEET_LOST_END_MS: the run is over and its finish line was lost. An
      // answer comes only from a run that was done; without one, how it ended is not known. Measured between the
      // app's lines, not up to now: one stray idle line and a gap after it end nothing.
      if (f->calm && after(f->sw.ui_at, f->calm_at, FLEET_LOST_END_MS)) {
        it->seconds = (f->calm_at - it->started_at) / 1000;
        if (f->answer[0]) item_done(f, now, true, NULL, NULL);
        else item_done(f, now, false, "the app went idle without reporting how the run ended", "other");
        return false;
      }
      // Quiet after its answer (suspended, or its lines are lost): the run was done all the same. Before the limit, which
      // may have passed while the app was silent. It lasted to the first idle line, or else to the last line we got.
      if (f->answer[0] && !sw_alive(&f->sw, now)) {
        it->seconds = ((f->sw.ui.phase == SW_STANDBY ? f->calm_at : f->sw.ui_at) - it->started_at) / 1000;
        item_done(f, now, true, NULL, NULL);
        return false;
      }
      // While the app says idle the limit waits: the next lines end the run above, or it runs on (or goes quiet). After
      // an answer it waits too, but not for ever.
      if (!f->calm && after(now, it->started_at, f->timeout_ms + (f->answer[0] ? FLEET_ANSWERED_MS : 0))) {
        snprintf(why, sizeof why, "timed out after %lu s", (unsigned long)(f->timeout_ms / 1000));
        item_done(f, now, false, why, "timeout");
        return say(out, n, "btn stop");
      }
      if (!sw_alive(&f->sw, now)) item_done(f, now, false, "the app stopped sending updates (closed, or suspended by iOS)", "other");
      return false;
  }
  return false;
}

// ---- the console ----

static size_t put(char *out, size_t n, size_t o, const char *s);
static size_t put_str(char *out, size_t n, size_t o, const char *s);

// First word of a line, and whether anything follows it.
static bool word_is(const char *line, const char *w, bool *has_arg) {
  size_t l = strlen(w);
  if (strncmp(line, w, l) || (line[l] && line[l] != ' ')) return false;
  const char *rest = line + l;
  while (*rest == ' ') rest++;
  *has_arg = *rest != 0;
  return true;
}

const char *fleet_console_refused(const char *line) {
  bool arg;
  if (word_is(line, "fleet", &arg) && arg) return "changing the server settings from the server could cut the board off";
  if (word_is(line, "net", &arg) && arg) return "changing the Wi-Fi from the server could cut the board off";
  if ((word_is(line, "hidmode", &arg) || word_is(line, "ptrmode", &arg)) && arg)
    return "switching input restarts the board, and USB input turns the fleet link off";
  if (word_is(line, "unpair", &arg)) return "unpairing would drop the iPhone's link";
  if (word_is(line, "ota", &arg)) return "updates do not go through the console";
  if (word_is(line, "snap", &arg) || word_is(line, "bench", &arg) || word_is(line, "stream", &arg))
    return "video goes to the app's link, not to the server (screenshots: a later version)";
  return NULL;
}

static void console_add(fleet *f, const char *line, const char *reply) {
  char cut[FLEET_REPLY_MAX + 1];
  fleet_cut(reply, cut, FLEET_REPLY_MAX);
  char *buf = f->console_out;
  size_t room = sizeof f->console_out, o = f->console_len;
  if (o) o = put(buf, room, o, ",");
  o = put(buf, room, o, "{\"line\":");
  o = put_str(buf, room, o, line);
  o = put(buf, room, o, ",\"reply\":");
  o = put_str(buf, room, o, cut);
  o = put(buf, room, o, "}");
  if (o < room) f->console_len = o;
  else {  // full: keep what fits, end with a note (always room for it: replies stop well before the end)
    buf[f->console_len] = 0;
    f->console_err = true;
  }
  if (!strncmp(reply, "err", 3)) f->console_err = true;
}

static void console_done(fleet *f) {
  f->state = FLEET_DONE;
  f->report = true;
}

bool fleet_console_next(fleet *f, uint32_t now, char *line, size_t n) {
  if (f->state != FLEET_CONSOLE || f->line_out || f->cancel) return false;
  while (f->line_cur < f->nlines) {
    if ((int32_t)(now - f->next_at) < 0) return false;
    const char *l = f->lines[f->line_cur];
    unsigned long ms;
    char rest;
    if (sscanf(l, "wait %lu%c", &ms, &rest) == 1) {  // `wait MS`: a pause here (a routine's steps), no board command
      if (ms > FLEET_WAIT_MAX_MS) ms = FLEET_WAIT_MAX_MS;
      console_add(f, l, "ok");
      f->line_cur++;
      f->next_at = now + (uint32_t)ms;
      continue;
    }
    const char *why = fleet_console_refused(l);
    if (!why) {
      copy(line, n, l);
      f->line_out = true;
      return true;
    }
    char reply[FLEET_ERR_MAX + 1];
    snprintf(reply, sizeof reply, "err not allowed from the dashboard: %s", why);
    console_add(f, l, reply);
    f->line_cur++;
  }
  console_done(f);
  return false;
}

void fleet_console_reply(fleet *f, const char *reply, uint32_t now) {
  if (f->state != FLEET_CONSOLE || !f->line_out) return;
  console_add(f, f->lines[f->line_cur], reply);
  f->line_out = false;
  f->line_cur++;
  f->next_at = now + f->gap_ms;
  if (f->line_cur >= f->nlines) console_done(f);
}

// ---- reports ----

static const char *item_status(uint8_t s) {
  static const char *const names[] = {"pending", "running", "ok", "failed", "skipped"};
  return s < 5 ? names[s] : "pending";
}

static size_t put(char *out, size_t n, size_t o, const char *s) {
  size_t l = strlen(s);
  if (o < n) snprintf(out + o, n - o, "%s", s);
  return o + l;
}

static size_t put_str(char *out, size_t n, size_t o, const char *s) {
  return o + fleet_json_str(o < n ? out + o : NULL, o < n ? n - o : 0, s);
}

static size_t items_json(const fleet *f, uint32_t now, char *out, size_t n, size_t o) {
  o = put(out, n, o, "[");
  for (int i = 0; i < f->n; i++) {
    const fleet_item *it = &f->items[i];
    char num[64];
    uint32_t secs = it->state == FLEET_ITEM_RUNNING ? (now - it->started_at) / 1000 : it->seconds;
    o = put(out, n, o, i ? ",{\"name\":" : "{\"name\":");
    o = put_str(out, n, o, it->name);
    snprintf(num, sizeof num, ",\"status\":\"%s\",\"seconds\":%lu,\"help\":%s", item_status(it->state),
             (unsigned long)secs, it->help ? "true" : "false");
    o = put(out, n, o, num);
    if (it->step > 0 || it->limit > 0) {
      snprintf(num, sizeof num, ",\"step\":%ld,\"limit\":%ld", (long)it->step, (long)it->limit);
      o = put(out, n, o, num);
    }
    if (it->error[0]) {
      o = put(out, n, o, ",\"error\":");
      o = put_str(out, n, o, it->error);
    }
    if (it->reason[0] && it->state != FLEET_OK) {  // [a-z_] only (sw_parse, or the board's own): no escaping needed
      o = put(out, n, o, ",\"reason\":\"");
      o = put(out, n, o, it->reason);
      o = put(out, n, o, "\"");
    }
    o = put(out, n, o, "}");
  }
  return put(out, n, o, "]");
}

bool fleet_take_report(fleet *f, uint32_t now, char *status, size_t sn, char *result, size_t rn) {
  if (!f->report) return false;
  f->report = false;
  bool final = f->state == FLEET_DONE;
  if (f->kind == FLEET_CMD_BOARD) {  // only the end is reported: every line with its reply
    copy(status, sn, f->console_err || f->cancel ? "failed" : "success");
    size_t o = put(result, rn, 0, "{\"replies\":[");
    o = put(result, rn, o, f->console_out);
    o = put(result, rn, o, "]");
    if (f->cancel) o = put(result, rn, o, ",\"error\":\"cancelled from the dashboard\"");
    else if (f->console_err) o = put(result, rn, o, ",\"error\":\"a line was refused or answered err\"");
    put(result, rn, o, "}");
    f->state = FLEET_NONE;
    f->ended = true;
    f->ended_at = now;
    return true;
  }
  bool ok = true;
  const char *err = NULL;
  for (int i = 0; i < f->n; i++)
    if (f->items[i].state != FLEET_OK) { ok = false; if (!err && f->items[i].error[0]) err = f->items[i].error; }
  copy(status, sn, !final ? "running" : ok ? "success" : "failed");
  size_t o = put(result, rn, 0, "{\"intents\":");
  o = items_json(f, now, result, rn, o);
  if (f->answer[0]) { o = put(result, rn, o, ",\"answer\":"); o = put_str(result, rn, o, f->answer); }
  if (final && err) { o = put(result, rn, o, ",\"error\":"); o = put_str(result, rn, o, err); }
  if (!f->n) o = put(result, rn, o, ",\"stopped\":true");
  if (final && !ok && f->log_len) {
    // The app's log tail, last: as many of its newest whole lines as the result still has room for.
    static const char key[] = ",\"log\":";
    const char *tail = f->log;
    size_t fixed = o + sizeof key - 1 + 2;  // the key, the closing brace, the terminator
    while (*tail && fixed + fleet_json_str(NULL, 0, tail) > rn) {
      const char *nl = strchr(tail, '\n');
      tail = nl ? nl + 1 : "";
    }
    if (*tail) {
      o = put(result, rn, o, key);
      o = put_str(result, rn, o, tail);
    }
  }
  put(result, rn, o, "}");
  if (final) {
    f->state = FLEET_NONE;
    f->ended = true;
    f->ended_at = now;
  }
  return true;
}

static size_t state_json(const fleet *f, uint32_t now, char *out, size_t n, bool progress) {
  const char *why;
  bool ready = fleet_ready(f, now, &why);
  char head[64];
  snprintf(head, sizeof head, "{\"ready\":%s,\"app\":%d,\"hid\":%d,\"why\":", ready ? "true" : "false", f->app, f->hid);
  size_t o = put(out, n, 0, head);
  o = put_str(out, n, o, why);
  o = put(out, n, o, ",\"intents\":[");
  for (int i = 0; f->picks_known && i < f->sw.ui.npicks; i++) {
    if (i) o = put(out, n, o, ",");
    o = put_str(out, n, o, f->sw.ui.picks[i]);
  }
  o = put(out, n, o, "]");
  if (f->state == FLEET_CONSOLE) {
    char line[48];
    snprintf(line, sizeof line, "\",\"state\":\"console\",\"line\":%d,\"lines\":%d}", f->line_cur, f->nlines);
    o = put(out, n, o, ",\"run\":{\"command_id\":");
    o = put_str(out, n, o, f->cmd_id);
    o = put(out, n, o, line + 1);  // skip the quote: put_str closed the id's string
  } else if (fleet_busy(f) && f->n) {
    static const char *const states[] = {"none", "waiting", "starting", "running", "finishing", "done"};
    o = put(out, n, o, ",\"run\":{\"command_id\":");
    o = put_str(out, n, o, f->cmd_id);
    o = put(out, n, o, ",\"state\":\"");
    o = put(out, n, o, states[f->state < 6 ? f->state : 0]);
    o = put(out, n, o, "\",\"intent\":");
    o = put_str(out, n, o, f->items[f->cur < f->n ? f->cur : f->n - 1].name);
    if (progress && f->state == FLEET_RUNNING && f->sw.live) {  // the app's last `ui` line is about this intent
      const sw_ui *u = &f->sw.ui;
      char num[72], text[FLEET_TEXT_MAX + 1];
      snprintf(num, sizeof num, ",\"step\":%ld,\"limit\":%ld,\"phase\":\"%s\"", (long)u->step, (long)u->limit,
               sw_phase_name(u->phase));
      o = put(out, n, o, num);
      fleet_cut(u->text, text, FLEET_TEXT_MAX);
      if (text[0]) { o = put(out, n, o, ",\"text\":"); o = put_str(out, n, o, text); }
      if (u->warn[0]) { o = put(out, n, o, ",\"w\":"); o = put_str(out, n, o, u->warn); }
    }
    o = put(out, n, o, ",\"intents\":");
    o = items_json(f, now, out, n, o);
    o = put(out, n, o, "}");
  }
  return put(out, n, o, "}");
}

size_t fleet_state_json(const fleet *f, uint32_t now, char *out, size_t n) {
  size_t need = state_json(f, now, out, n, true);
  if (need >= n) need = state_json(f, now, out, n, false);  // too long: the run's progress goes first
  return need;
}
#endif
