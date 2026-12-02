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
  FLEET_ANSWER_MAX = 400,   // the app's answer to a finished task (`answer` lines), kept for the result
};

enum {
  FLEET_IDLE_WAIT_MS = 60000,    // the app still runs something else this long: the intent fails (busy)
  FLEET_START_MS = 30000,        // `btn run` sent and no run started this long: the app refused it
  FLEET_ANSWER_MS = 2500,        // after the last intent finished, wait this long for its `answer` lines
  FLEET_GAP_MS = 3000,           // between two intents of a series: the app wraps up the last run first
  FLEET_TIMEOUT_DEFAULT_S = 900, // one intent's limit unless the command sets timeout_s
  FLEET_TIMEOUT_MAX_S = 3600,
};

enum fleet_state { FLEET_NONE, FLEET_WAIT_IDLE, FLEET_STARTING, FLEET_RUNNING, FLEET_ANSWER, FLEET_DONE };
enum fleet_item_state { FLEET_PENDING, FLEET_ITEM_RUNNING, FLEET_OK, FLEET_FAILED, FLEET_SKIPPED };
enum fleet_kind { FLEET_CMD_RUN, FLEET_CMD_STOP, FLEET_CMD_UNKNOWN };

typedef struct {
  char name[SW_PICK_MAX + 1];  // as the app sends it in `picks` (its first 24 bytes)
  uint8_t state;               // fleet_item_state
  uint32_t started_at;
  uint32_t seconds;
  bool help;                   // the run asked for help on the phone at some point
  char error[FLEET_ERR_MAX + 1];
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
  bool cancel;        // the server cancelled the command
  char answer[FLEET_ANSWER_MAX + 1];
  bool report;        // something the server should hear about (fleet_take_report)
  bool send_stop;     // a `stop` command found a run on the phone: `btn stop` on the next tick
} fleet;

void fleet_init(fleet *f);

// From the app (Bluetooth), in the order they come.
void fleet_link(fleet *f, bool app, bool hid, uint32_t now);  // the app's link and the phone's pointer, every loop
bool fleet_ui_line(fleet *f, const char *arg, uint32_t now);  // `ui <json>` | `ui off`; false: not understood
int fleet_picks_line(fleet *f, const char *arg);              // `picks ["name", ...]`; -1 bad, else count
void fleet_answer_line(fleet *f, const char *arg, bool more);  // `answer <text>` / `answer+ <more>`

// Ready for a command: the app is linked and sends its state, the pointer is paired, the quick intents are known
// and nothing runs. why (optional) gets the reason when not.
bool fleet_ready(const fleet *f, uint32_t now, const char **why);
bool fleet_busy(const fleet *f);  // a command is being worked on (until fleet_take_report hands over its end)

// Parse one command object from the server ({"id","command_type","payload"}, the dashboard's
// GET /api/v1/esp32/fleet/commands). False: not even an id (nothing to ack).
bool fleet_parse_command(const char *json, fleet_cmd *out);
// Take a command. Run commands start a job; a stop is answered at once. False: refused, err says why (ack failed).
bool fleet_start(fleet *f, const fleet_cmd *c, uint32_t now, char *err, size_t n);
void fleet_cancel(fleet *f);  // the server cancelled the job's command

// Timeouts and the next step. True: out holds a line for the app (`btn run <i>`, `btn stop`).
bool fleet_tick(fleet *f, uint32_t now, char *out, size_t n);

// A report for the server about the job: status ("running", "success", "failed") and the result JSON. True when
// there is one; after a final one (success/failed) the job is over and fleet_busy() is false.
bool fleet_take_report(fleet *f, uint32_t now, char *status, size_t sn, char *result, size_t rn);

// What the heartbeat carries about intents: {"ready":..,"why":..,"app":..,"hid":..,"intents":[..],"run":{..}}.
size_t fleet_state_json(const fleet *f, uint32_t now, char *out, size_t n);

// Helpers, exposed for the tests.
int fleet_find_pick(const fleet *f, const char *name);  // index into the picks, -1 none, -2 more than one
void fleet_cut(const char *in, char *out, size_t bytes);  // the app's StopWatchUI.truncated: whole UTF-8 characters
size_t fleet_json_str(char *out, size_t n, const char *s);  // s as a JSON string with quotes; returns the length

#ifdef __cplusplus
}
#endif
