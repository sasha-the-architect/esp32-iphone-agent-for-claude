#pragma once
// Fleet link: a dashboard server queues work for this board, and the board has the iOS app run the phone's saved
// intents (docs/fleet-server.md). The board does not replay anything itself: it asks the app with the StopWatch
// quick-intent line `btn run <i>` (docs/ble-protocol.md, "StopWatch quick intents") and follows the run through the
// app's `ui` lines. This is the state machine only, without Wi-Fi or Bluetooth: pure C, host tested in
// hardware/tests (fleet_link.cpp does the HTTPS and the Bluetooth).
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../ui/sw_model.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
  FLEET_ID_MAX = 48,        // a command id (the dashboard's UUIDs are 36)
  FLEET_ITEMS = 8,          // intents in one series
  FLEET_ERR_MAX = 160,
  FLEET_ANSWER_MAX = 600,   // the app's answer to a finished task (`answer` lines; the app caps it at 600 bytes)
  FLEET_LINES = 20,         // board command lines in one `board` command (the dashboard's console)
  FLEET_LINE_MAX = 200,     // one line, as the board's own command lines (BLE writes are about this size)
  FLEET_REPLY_MAX = 600,    // one reply kept for the result (`logs` pages are longer: the rest is cut)
  FLEET_CONSOLE_OUT = 3600, // all replies of one `board` command, as JSON (fits the result's 4 KB)
  FLEET_TEXT_MAX = 80,      // the app's words in the heartbeat's run (`ui` t is 80 bytes already: SW_TEXT_MAX)
  FLEET_LOG_MAX = 2048,     // the newest of the app's `log` lines during a run, for a failed result's "log"
  FLEET_LOG_LINE = 240,     // one of them (a BLE write is shorter)
};

enum {
  FLEET_IDLE_WAIT_MS = 60000,    // the app still runs something else this long: the intent fails (busy)
  FLEET_START_MS = 30000,        // `btn run` sent and no run started this long: the app refused it
  FLEET_ANSWER_MS = 2500,        // after the last intent finished, wait this long for its `answer` lines
  FLEET_GAP_MS = 3000,           // between two intents of a series: the app wraps up the last run first
  // After a run the app says it is idle before it takes a new one: it still wraps up (release, home, reset, stream
  // off) and its `ui` lines may stop for a moment. So between two intents of a series, and for a first intent right
  // after the last command ended, `btn run` waits until the app has been linked and idle this long without a break
  // (PB5 2026-12-22: a press 3 s after a stop was ignored, one 40 s later ran). 20 s from manina's docs
  // (https://manina.ai/docs/cli): "While the iPhone app drives the phone, and for about 20 seconds after, pointer and
  // keyboard commands fail with `busy: the app is using the phone`". Longer than SW_STALE_MS: the app's `ui` lines
  // (every 5 s) keep it alive through the settle; FLEET_IDLE_WAIT_MS still bounds the whole wait.
  FLEET_SETTLE_MS = 20000,
  FLEET_START_RETRY_MS = 15000,  // `btn run` sent, the app idle and no run this long: press once more (still
                                 // FLEET_START_MS from the first press to fail)
  // A running intent whose app has said idle this long, first to last `ui` line without a break, is over although no
  // finish line came. The app sends that line once, without a reply, and 5 s later at most replaces it with idle for
  // good (PB5 2026-12-21, c863b785: ten more minutes "busy", then "timed out"). Idle repeats every 5 s, so 8 s takes a
  // third line (or the second, if one between was lost): 10 to 15 s after the run ended. More than one 5 s period, so
  // a blip of two lines is not enough; not 10 s, which a line a little early would miss.
  FLEET_LOST_END_MS = 8000,
  // An answer came but nothing yet says the run is over: the intent's limit waits this much longer, for the app's next
  // idle line (5 s at most, one or two may be lost) or its silence (SW_STALE_MS). Run lines that go on still end there.
  FLEET_ANSWERED_MS = 20000,
  FLEET_TIMEOUT_DEFAULT_S = 900, // one intent's limit unless the command sets timeout_s
  FLEET_TIMEOUT_MAX_S = 3600,
  FLEET_LINE_GAP_MS = 100,       // between two console lines unless gap_ms says otherwise: iOS drops keys sent
                                 // back to back (upstream's CLI keeps 80 ms, cli/internal/daemon/conn.go KeyGap)
  FLEET_LINE_GAP_MAX_MS = 10000,
  FLEET_WAIT_MAX_MS = 30000,  // a console `wait MS` line (a routine's pause): at most this long
};

enum fleet_state { FLEET_NONE, FLEET_WAIT_IDLE, FLEET_STARTING, FLEET_RUNNING, FLEET_ANSWER, FLEET_DONE, FLEET_CONSOLE };
enum fleet_item_state { FLEET_PENDING, FLEET_ITEM_RUNNING, FLEET_OK, FLEET_FAILED, FLEET_SKIPPED };
// FLEET_CMD_SNAP (the phone's screen) and FLEET_CMD_OTA (a firmware update) never reach fleet_start: the link does
// them itself (fleet_link.cpp).
enum fleet_kind { FLEET_CMD_RUN, FLEET_CMD_STOP, FLEET_CMD_UNKNOWN, FLEET_CMD_BOARD, FLEET_CMD_SNAP, FLEET_CMD_OTA };

typedef struct {
  char name[SW_PICK_MAX + 1];  // as the app sends it in `picks` (its first 24 bytes)
  uint8_t state;               // fleet_item_state
  uint32_t started_at;
  uint32_t seconds;
  bool help;                   // the run asked for help on the phone at some point
  int32_t step, limit;         // the app's `ui` s / l: how far the run got (0 0: never said)
  char error[FLEET_ERR_MAX + 1];
  // Why it did not end ok, as a code for the dashboard ("reason"): the app's own (`ui` r: stopped, goal_not_reached,
  // model_unreachable, model_refused, screen_lost, pointer, timeout, start_failed, other) or the board's (timeout,
  // stopped, not_offered, cancelled, other). "": it ended ok, has not ended, or was skipped after a failure.
  char reason[SW_REASON_MAX + 1];
} fleet_item;

// A command from the server, parsed (fleet_parse_command).
typedef struct {
  char id[FLEET_ID_MAX + 1];
  uint8_t kind;  // fleet_kind
  char type[32];
  char names[FLEET_ITEMS][SW_PICK_MAX + 1];
  uint8_t n;
  bool stop_on_failure;
  uint32_t timeout_s;
  // `board`: the board's own command lines (`type hello`, `key enter`, `move 10 0`, `logs 0`, `status`, ...)
  char lines[FLEET_LINES][FLEET_LINE_MAX + 1];
  uint8_t nlines;
  bool line_too_long;
  uint32_t gap_ms;
} fleet_cmd;

typedef struct {
  sw_ctl sw;          // the app's `ui` lines and `picks` (sw_model.h): what runs, the quick intents
  bool picks_known;   // a `picks` line came since the app linked
  bool app, hid;      // the app's Bluetooth link, the phone's Bluetooth pointer

  // The job: one command, one or more intents in a row.
  uint8_t state;      // fleet_state
  char cmd_id[FLEET_ID_MAX + 1];
  fleet_item items[FLEET_ITEMS];
  uint8_t n, cur;
  bool stop_on_failure;
  uint32_t timeout_ms;
  uint32_t at;        // when the current state began
  bool settle;        // the first intent waits for FLEET_SETTLE_MS too (the last command ended just before)
  bool resent;        // the current intent's `btn run` went a second time (FLEET_START_RETRY_MS)
  // The app linked, sending its state and running nothing since calm_at, without a break (FLEET_SETTLE_MS,
  // FLEET_LOST_END_MS).
  bool calm;
  uint32_t calm_at;
  bool ended;         // a command ended since boot, at ended_at
  uint32_t ended_at;
  bool cancel;        // the server cancelled the command
  char answer[FLEET_ANSWER_MAX + 1];
  bool report;        // something the server should hear about (fleet_take_report)
  bool send_stop;     // a `stop` command found a run on the phone: `btn stop` on the next tick
  uint8_t kind;       // the job's fleet_kind

  // A `board` command (the dashboard's console): its lines run one at a time in loop(), gap_ms apart.
  char lines[FLEET_LINES][FLEET_LINE_MAX + 1];
  uint8_t nlines, line_cur;
  bool line_out;      // a line was handed out (fleet_console_next) and its reply has not come back yet
  uint32_t gap_ms, next_at;
  bool console_err;   // a line was refused or answered `err ...`
  char console_out[FLEET_CONSOLE_OUT + 1];  // the replies so far, JSON objects separated by commas
  size_t console_len;

  // The app's `log` lines while a run command goes (fleet_log_line): whole lines, '\n' after each, the oldest
  // dropped first. A failed run's result carries the tail ("log").
  char log[FLEET_LOG_MAX + 1];
  size_t log_len;
} fleet;

void fleet_init(fleet *f);

// From the app (Bluetooth), in the order they come.
void fleet_link(fleet *f, bool app, bool hid, uint32_t now);  // the app's link and the phone's pointer, every loop
bool fleet_ui_line(fleet *f, const char *arg, uint32_t now);  // `ui <json>` | `ui off`; false: not understood
int fleet_picks_line(fleet *f, const char *arg);              // `picks ["name", ...]`; -1 bad, else count
void fleet_answer_line(fleet *f, const char *arg, bool more);  // `answer <text>` / `answer+ <more>`
void fleet_log_line(fleet *f, const char *line);              // `log <line>`: kept only while a run command goes

// Ready for a command: the app is linked and sends its state, the pointer is paired, the quick intents are known
// and nothing runs. why (optional) gets the reason when not.
bool fleet_ready(const fleet *f, uint32_t now, const char **why);
bool fleet_busy(const fleet *f);  // a command is being worked on (until fleet_take_report hands over its end)
bool fleet_running(const fleet *f);  // the app runs one of the command's intents now (the click guard's "a run")

// Parse one command object from the server ({"id","command_type","payload"}, the dashboard's
// GET /api/v1/esp32/fleet/commands). False: not even an id (nothing to ack).
bool fleet_parse_command(const char *json, fleet_cmd *out);
// Take a command. Run commands start a job; a stop is answered at once. False: refused, err says why (ack failed).
bool fleet_start(fleet *f, const fleet_cmd *c, uint32_t now, char *err, size_t n);
void fleet_cancel(fleet *f);  // the server cancelled the job's command

// Timeouts and the next step. True: out holds a line for the app (`btn run <i>`, `btn stop`).
bool fleet_tick(fleet *f, uint32_t now, char *out, size_t n);

// A report for the server about the job: status ("running", "success", "failed") and the result JSON. True when
// there is one; after a final one (success/failed) the job is over and fleet_busy() is false. A failed run's result
// ends with "log": as much of the app's log tail (whole lines) as rn leaves room for.
bool fleet_take_report(fleet *f, uint32_t now, char *status, size_t sn, char *result, size_t rn);

// What the heartbeat carries about intents: {"ready":..,"why":..,"app":..,"hid":..,"intents":[..],"run":{..}}.
// While an intent runs, run also says where the app is (step, limit, phase, text, w); those go first when n is short.
size_t fleet_state_json(const fleet *f, uint32_t now, char *out, size_t n);

// The dashboard's console (`board` commands). loop() asks for the next line when it is due, runs it as the board's
// own command and hands the reply back; the job ends after the last line (fleet_take_report: success, or failed when
// a line answered `err`). Lines that would cut the board off from the dashboard are refused, not run.
bool fleet_console_next(fleet *f, uint32_t now, char *line, size_t n);
void fleet_console_reply(fleet *f, const char *reply, uint32_t now);
const char *fleet_console_refused(const char *line);  // why a line may not run from the dashboard; NULL: it may

// Helpers, exposed for the tests.
int fleet_find_pick(const fleet *f, const char *name);  // index into the picks, -1 none, -2 more than one
void fleet_cut(const char *in, char *out, size_t bytes);  // the app's StopWatchUI.truncated: whole UTF-8 characters
size_t fleet_json_str(char *out, size_t n, const char *s);  // s as a JSON string with quotes; returns the length

#ifdef __cplusplus
}
#endif
