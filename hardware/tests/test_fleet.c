// Host tests for the fleet link state machine (src/fleet/fleet.h): the server's commands in, the app's `picks` and
// `ui` lines in, `btn` lines and reports out. Usage: make -C hardware/tests fleet (also part of `make test`).
#include <stdio.h>
#include <string.h>
#include "../hid_bridge/src/fleet/fleet.h"
#include "cJSON.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static const char *IDLE = "{\"m\":\"idle\",\"p\":\"standby\",\"s\":0,\"l\":0,\"t\":\"\"}";
static const char *RUN = "{\"m\":\"acting\",\"p\":\"running\",\"s\":2,\"l\":20,\"t\":\"Opening Clock\",\"e\":4}";
static const char *HELP = "{\"m\":\"listening\",\"p\":\"help\",\"s\":3,\"l\":20,\"t\":\"Enter the code\"}";
static const char *DONE = "{\"m\":\"success\",\"p\":\"standby\",\"f\":true,\"e\":42}";
static const char *FAIL = "{\"m\":\"failure\",\"p\":\"standby\",\"f\":true,\"e\":7}";

// An app linked, its pointer paired, idle, with three quick intents.
static void ready(fleet *f, uint32_t now) {
  fleet_init(f);
  fleet_link(f, true, true, now);
  CHECK(fleet_picks_line(f, "[\"Morning feed\",\"Post draft\",\"Like 5 posts\"]") == 3);
  CHECK(fleet_ui_line(f, IDLE, now));
}

// The app's idle `ui` line every 5 s from `from` up to (not at) `to`, as a live app repeats it: the settle
// (FLEET_SETTLE_MS) is longer than SW_STALE_MS, so a test that waits it out must keep the app sending. Lines and
// ticks must go in time order: a tick before the last line's time reads the app as long gone.
static void live_idle(fleet *f, uint32_t from, uint32_t to) {
  for (uint32_t t = from; t < to; t += 5000) CHECK(fleet_ui_line(f, IDLE, t));
}

static void cmd(fleet_cmd *c, const char *json) { CHECK(fleet_parse_command(json, c)); }

static void test_parse(void) {
  fleet_cmd c;
  cmd(&c, "{\"id\":\"a1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"},\"priority\":5}");
  CHECK(c.kind == FLEET_CMD_RUN && c.n == 1 && !strcmp(c.names[0], "Morning feed") && c.stop_on_failure);
  CHECK(c.timeout_s == FLEET_TIMEOUT_DEFAULT_S && !strcmp(c.id, "a1"));
  cmd(&c, "{\"id\":\"a2\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"A\",\"B\",7,\"\"],"
          "\"stop_on_failure\":false,\"timeout_s\":3}}");
  CHECK(c.kind == FLEET_CMD_RUN && c.n == 2 && !strcmp(c.names[1], "B") && !c.stop_on_failure && c.timeout_s == 10);
  cmd(&c, "{\"id\":\"a3\",\"command_type\":\"run_intent\",\"payload\":\"{\\\"name\\\":\\\"X\\\"}\"}");  // payload as a string
  CHECK(c.n == 1 && !strcmp(c.names[0], "X"));
  cmd(&c, "{\"id\":\"a4\",\"command_type\":\"tap\",\"payload\":{\"x\":1,\"y\":2}}");
  CHECK(c.kind == FLEET_CMD_UNKNOWN);
  cmd(&c, "{\"id\":\"a5\",\"command_type\":\"stop\"}");
  CHECK(c.kind == FLEET_CMD_STOP);
  // A name longer than a pick is cut the way the app cuts it: whole UTF-8 characters within 24 bytes.
  cmd(&c, "{\"id\":\"a6\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"打开设置然后发送消息给张三\"}}");
  CHECK(strlen(c.names[0]) == 24);
  CHECK(!fleet_parse_command("{\"command_type\":\"stop\"}", &c));  // no id: nothing to ack
  CHECK(!fleet_parse_command("not json", &c));
}

static void test_ready_reasons(void) {
  fleet f;
  const char *why;
  fleet_init(&f);
  CHECK(!fleet_ready(&f, 0, &why) && strstr(why, "not connected"));
  fleet_link(&f, true, false, 0);
  CHECK(!fleet_ready(&f, 0, &why) && strstr(why, "no run state"));
  fleet_ui_line(&f, IDLE, 0);
  CHECK(!fleet_ready(&f, 0, &why) && strstr(why, "pointer"));
  fleet_link(&f, true, true, 0);
  CHECK(!fleet_ready(&f, 0, &why) && strstr(why, "quick intents"));
  fleet_picks_line(&f, "[\"A\"]");
  CHECK(fleet_ready(&f, 0, &why) && !*why);
  CHECK(!fleet_ready(&f, SW_STALE_MS + 1, &why));  // the app went quiet
  fleet_ui_line(&f, RUN, 100);
  CHECK(!fleet_ready(&f, 100, &why) && strstr(why, "running a task"));
  fleet_link(&f, false, true, 200);  // the app's link went: its picks went with it
  fleet_link(&f, true, true, 300);
  fleet_ui_line(&f, IDLE, 300);
  CHECK(!fleet_ready(&f, 300, &why) && strstr(why, "quick intents"));
}

static void test_run_one(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  ready(&f, 0);
  cmd(&c, "{\"id\":\"c1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"post DRAFT\"}}");  // any case
  CHECK(fleet_start(&f, &c, 0, err, sizeof err) && fleet_busy(&f));
  CHECK(fleet_tick(&f, 10, line, sizeof line) && !strcmp(line, "btn run 1"));
  CHECK(!fleet_take_report(&f, 10, st, sizeof st, res, sizeof res));  // nothing to say until it runs
  CHECK(!fleet_tick(&f, 20, line, sizeof line));
  fleet_ui_line(&f, RUN, 1000);
  CHECK(fleet_take_report(&f, 1000, st, sizeof st, res, sizeof res) && !strcmp(st, "running"));
  CHECK(strstr(res, "\"status\":\"running\""));
  fleet_ui_line(&f, HELP, 5000);
  CHECK(fleet_take_report(&f, 5000, st, sizeof st, res, sizeof res) && strstr(res, "\"help\":true"));
  fleet_ui_line(&f, RUN, 9000);
  fleet_ui_line(&f, DONE, 43000);
  fleet_answer_line(&f, "Posted the \"draft\"", false);
  fleet_answer_line(&f, " to 3 accounts", true);
  CHECK(fleet_take_report(&f, 43000, st, sizeof st, res, sizeof res) && !strcmp(st, "running"));
  CHECK(!fleet_tick(&f, 43000 + FLEET_ANSWER_MS - 1, line, sizeof line) && fleet_busy(&f));
  fleet_tick(&f, 43000 + FLEET_ANSWER_MS, line, sizeof line);
  CHECK(fleet_take_report(&f, 46000, st, sizeof st, res, sizeof res) && !strcmp(st, "success"));
  CHECK(strstr(res, "\"seconds\":42") && strstr(res, "\"answer\":\"Posted the \\\"draft\\\" to 3 accounts\""));
  {  // a long answer keeps 600 bytes and never ends on half a character
    fleet g; fleet_init(&g); g.state = FLEET_ANSWER;
    char big[700]; memset(big, 'a', 599); strcpy(big + 599, "\xc3\xa9\xc3\xa9");  // 599 + "éé"
    fleet_answer_line(&g, big, false);
    CHECK(strlen(g.answer) == 599 && g.answer[598] == 'a');
    fleet_answer_line(&g, "x", false); fleet_answer_line(&g, big + 2, true);  // "x" + 597 a + "é" fills 600 exactly
    CHECK(strlen(g.answer) == 600 && (unsigned char)g.answer[599] == 0xa9);
  }
  CHECK(!fleet_busy(&f));
  CHECK(fleet_ready(&f, 46000, NULL));
}

static void test_series_and_failure(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  ready(&f, 0);
  cmd(&c, "{\"id\":\"c2\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Like 5 posts\",\"Post draft\"]}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(fleet_tick(&f, 0, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 200);
  CHECK(fleet_take_report(&f, 200, st, sizeof st, res, sizeof res) && !strcmp(st, "running"));
  // The next one waits for the app to be idle again.
  CHECK(!fleet_tick(&f, 300, line, sizeof line));
  fleet_ui_line(&f, IDLE, 400);
  // ... and settled: idle since the finish line at 200, without a break, for FLEET_SETTLE_MS.
  CHECK(!fleet_tick(&f, 200 + FLEET_GAP_MS, line, sizeof line));
  live_idle(&f, 5400, 200 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 200 + FLEET_SETTLE_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, 200 + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 2"));
  uint32_t p = 200 + FLEET_SETTLE_MS;  // pressed
  fleet_ui_line(&f, RUN, p + 300);
  fleet_ui_line(&f, FAIL, p + 400);
  fleet_tick(&f, p + 400 + FLEET_ANSWER_MS, line, sizeof line);
  fleet_take_report(&f, p + 3800, st, sizeof st, res, sizeof res);  // the running one first
  CHECK(fleet_take_report(&f, p + 3800, st, sizeof st, res, sizeof res) || !strcmp(st, "failed"));
  CHECK(!strcmp(st, "failed") && strstr(res, "\"status\":\"skipped\"") && strstr(res, "reported the task failed"));
  CHECK(!fleet_busy(&f));

  // Without stop_on_failure the series goes on.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"c3\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Nope\",\"Morning feed\"],\"stop_on_failure\":false}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(!fleet_tick(&f, 0, line, sizeof line));  // "Nope" is not a pick: failed at once
  CHECK(strstr(f.items[0].error, "not among") && strstr(f.items[0].error, "'Morning feed'"));
  CHECK(!fleet_tick(&f, 1, line, sizeof line));  // the gap between intents
  CHECK(!fleet_tick(&f, FLEET_GAP_MS, line, sizeof line));  // idle since 0, not settled yet
  live_idle(&f, 5000, FLEET_SETTLE_MS);
  CHECK(fleet_tick(&f, FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
}

static void test_timeouts(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  // The app never starts the run.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"t1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  for (uint32_t t = 4000; t <= FLEET_START_MS; t += 4000) fleet_ui_line(&f, IDLE, t);
  fleet_tick(&f, FLEET_START_MS, line, sizeof line);
  CHECK(f.items[0].state == FLEET_FAILED && strstr(f.items[0].error, "did not start"));

  // A run longer than its timeout is stopped.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"t2\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\",\"timeout_s\":60}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 1000);
  for (uint32_t t = 5000; t < 61000; t += 5000) { fleet_ui_line(&f, RUN, t); CHECK(!fleet_tick(&f, t, line, sizeof line)); }
  fleet_ui_line(&f, RUN, 61000);
  CHECK(fleet_tick(&f, 61000, line, sizeof line) && !strcmp(line, "btn stop"));
  CHECK(strstr(f.items[0].error, "timed out after 60 s"));

  // The app goes quiet mid-run (iOS suspended it).
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 1000);
  fleet_tick(&f, 1000 + SW_STALE_MS, line, sizeof line);
  CHECK(strstr(f.items[0].error, "stopped sending updates"));

  // The app's link drops.
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 1000);
  fleet_link(&f, false, false, 2000);
  fleet_tick(&f, 2000, line, sizeof line);
  CHECK(fleet_take_report(&f, 2000, st, sizeof st, res, sizeof res) && !strcmp(st, "failed") && strstr(res, "dropped"));
}

static void test_cancel_and_stop(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  ready(&f, 0);
  cmd(&c, "{\"id\":\"k1\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"]}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 100);
  fleet_cancel(&f);
  CHECK(fleet_tick(&f, 200, line, sizeof line) && !strcmp(line, "btn stop"));
  CHECK(fleet_take_report(&f, 200, st, sizeof st, res, sizeof res) && !strcmp(st, "failed") && strstr(res, "cancelled"));
  CHECK(strstr(res, "\"skipped\""));

  // A stop command while the phone runs something: `btn stop`, then success.
  ready(&f, 0);
  fleet_ui_line(&f, RUN, 100);
  cmd(&c, "{\"id\":\"k2\",\"command_type\":\"stop\"}");
  CHECK(fleet_start(&f, &c, 100, err, sizeof err));
  CHECK(fleet_tick(&f, 100, line, sizeof line) && !strcmp(line, "btn stop"));
  CHECK(fleet_take_report(&f, 100, st, sizeof st, res, sizeof res) && !strcmp(st, "success") && strstr(res, "\"stopped\":true"));

  // Refused: unknown command types, an empty run, a second command while busy.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"k3\",\"command_type\":\"tap\",\"payload\":{\"x\":1}}");
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "unsupported"));
  // `snap` is the link's own (it uploads the video); the state machine never starts it, busy or not
  cmd(&c, "{\"id\":\"k3s\",\"command_type\":\"snap\",\"payload\":{}}");
  CHECK(c.kind == FLEET_CMD_SNAP);
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "unsupported") && !fleet_busy(&f));
  cmd(&c, "{\"id\":\"k3o\",\"command_type\":\"ota\",\"payload\":{\"image_id\":3}}");  // the link's own too
  CHECK(c.kind == FLEET_CMD_OTA);
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "unsupported") && !fleet_busy(&f));
  cmd(&c, "{\"id\":\"k4\",\"command_type\":\"run_intent\",\"payload\":{}}");
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "no intent name"));
  cmd(&c, "{\"id\":\"k5\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "busy"));
}

static void test_json(void) {
  fleet f;
  char out[600];
  ready(&f, 0);
  fleet_state_json(&f, 0, out, sizeof out);
  CHECK(!strcmp(out, "{\"ready\":true,\"app\":1,\"hid\":1,\"why\":\"\",\"intents\":[\"Morning feed\",\"Post draft\",\"Like 5 posts\"]}"));
  char s[32];
  fleet_json_str(s, sizeof s, "a\"b\\c\n\x01");
  CHECK(!strcmp(s, "\"a\\\"b\\\\c\\n\\u0001\""));
  CHECK(fleet_json_str(s, 4, "abcdef") == 8 && !strcmp(s, "\"ab"));  // cut, returns the full length
  char cut[8];
  fleet_cut("héllo", cut, 3);
  CHECK(!strcmp(cut, "hé"));
  fleet_cut("hé", cut, 2);
  CHECK(!strcmp(cut, "h"));
  // A long state still ends as JSON when it fits, and never overruns when it does not.
  fleet_cmd c;
  char err[160];
  cmd(&c, "{\"id\":\"j1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  size_t need = fleet_state_json(&f, 0, out, sizeof out);
  CHECK(need < sizeof out && strstr(out, "\"run\":{\"command_id\":\"j1\",\"state\":\"waiting\""));
  char small[20];
  CHECK(fleet_state_json(&f, 0, small, sizeof small) == need && strlen(small) == sizeof small - 1);
}

// `wait MS` lines pause the routine without a board command; a bad one goes to the board (and fails there).
static void test_console_wait(void) {
  fleet f;
  fleet_cmd c;
  char line[FLEET_LINE_MAX + 1], st[16], res[4096], err[160];
  cmd(&c, "{\"id\":\"w1\",\"command_type\":\"board\",\"payload\":{\"lines\":[\"home\",\"wait 800\",\"click\",\"wait 99999\",\"key esc\",\"wait x\"],\"gap_ms\":100}}");
  fleet_init(&f);
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(fleet_console_next(&f, 0, line, sizeof line) && !strcmp(line, "home"));
  fleet_console_reply(&f, "ok", 10);
  CHECK(!fleet_console_next(&f, 109, line, sizeof line));  // the gap
  CHECK(!fleet_console_next(&f, 110, line, sizeof line));  // `wait 800` done here: its pause starts
  CHECK(!fleet_console_next(&f, 909, line, sizeof line));
  CHECK(fleet_console_next(&f, 910, line, sizeof line) && !strcmp(line, "click"));
  fleet_console_reply(&f, "ok", 920);
  CHECK(!fleet_console_next(&f, 1020, line, sizeof line));  // `wait 99999`: capped at 30 s
  CHECK(!fleet_console_next(&f, 1020 + FLEET_WAIT_MAX_MS - 1, line, sizeof line));
  CHECK(fleet_console_next(&f, 1020 + FLEET_WAIT_MAX_MS, line, sizeof line) && !strcmp(line, "key esc"));
  fleet_console_reply(&f, "ok", 40000);
  CHECK(fleet_console_next(&f, 40100, line, sizeof line) && !strcmp(line, "wait x"));  // not a pause
  fleet_console_reply(&f, "err unknown command", 40110);
  CHECK(fleet_take_report(&f, 40110, st, sizeof st, res, sizeof res));
  CHECK(strstr(res, "{\"line\":\"wait 800\",\"reply\":\"ok\"}") && strstr(res, "\"line\":\"key esc\""));
}

static void test_console(void) {
  fleet f;
  fleet_cmd c;
  char line[FLEET_LINE_MAX + 1], st[16], res[4096], err[160];
  // Parsing: one line, several, the gap, limits.
  cmd(&c, "{\"id\":\"b1\",\"command_type\":\"board\",\"payload\":{\"line\":\"  type hello  \"}}");
  CHECK(c.kind == FLEET_CMD_BOARD && c.nlines == 1 && !strcmp(c.lines[0], "type hello") && c.gap_ms == FLEET_LINE_GAP_MS);
  cmd(&c, "{\"id\":\"b2\",\"command_type\":\"board\",\"payload\":{\"lines\":[\"key cmd+space\",\"\",\"type Run\",3],\"gap_ms\":250}}");
  CHECK(c.nlines == 2 && !strcmp(c.lines[1], "type Run") && c.gap_ms == 250);

  // Runs without the app: lines one at a time, gap_ms apart, replies collected.
  fleet_init(&f);
  CHECK(fleet_start(&f, &c, 1000, err, sizeof err) && fleet_busy(&f));
  CHECK(fleet_console_next(&f, 1000, line, sizeof line) && !strcmp(line, "key cmd+space"));
  CHECK(!fleet_console_next(&f, 1000, line, sizeof line));  // waits for the reply
  fleet_console_reply(&f, "ok", 1100);
  CHECK(!fleet_console_next(&f, 1100 + 249, line, sizeof line));  // the gap
  CHECK(fleet_console_next(&f, 1350, line, sizeof line) && !strcmp(line, "type Run"));
  char state[600];
  fleet_state_json(&f, 1350, state, sizeof state);
  CHECK(strstr(state, "\"run\":{\"command_id\":\"b2\",\"state\":\"console\",\"line\":1,\"lines\":2}"));
  fleet_console_reply(&f, "ok", 1400);
  CHECK(fleet_take_report(&f, 1400, st, sizeof st, res, sizeof res) && !strcmp(st, "success"));
  CHECK(!strcmp(res, "{\"replies\":[{\"line\":\"key cmd+space\",\"reply\":\"ok\"},{\"line\":\"type Run\",\"reply\":\"ok\"}]}"));
  CHECK(!fleet_busy(&f));

  // Refused lines are answered without running; an err reply fails the command; the rest still runs.
  cmd(&c, "{\"id\":\"b3\",\"command_type\":\"board\",\"payload\":{\"lines\":[\"fleet off\",\"hidmode usb\",\"logs 0\",\"type x\",\"unpair\"]}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(fleet_console_next(&f, 0, line, sizeof line) && !strcmp(line, "logs 0"));
  fleet_console_reply(&f, "ok 10 10 a \"quoted\" log line", 10);
  CHECK(fleet_console_next(&f, 200, line, sizeof line) && !strcmp(line, "type x"));
  fleet_console_reply(&f, "err Bluetooth HID not paired", 210);
  CHECK(!fleet_console_next(&f, 400, line, sizeof line));  // unpair refused, then the end
  CHECK(fleet_take_report(&f, 400, st, sizeof st, res, sizeof res) && !strcmp(st, "failed"));
  CHECK(strstr(res, "\"line\":\"fleet off\",\"reply\":\"err not allowed from the dashboard"));
  CHECK(strstr(res, "a \\\"quoted\\\" log line") && strstr(res, "\"line\":\"unpair\""));
  CHECK(fleet_console_refused("fleet") == NULL && fleet_console_refused("net") == NULL);  // showing them is fine
  CHECK(fleet_console_refused("fleetx on") == NULL && fleet_console_refused("status") == NULL);

  // Limits and cancel.
  char big[400];
  memset(big, 'a', sizeof big - 1);
  big[sizeof big - 1] = 0;
  char json[600];
  snprintf(json, sizeof json, "{\"id\":\"b4\",\"command_type\":\"board\",\"payload\":{\"line\":\"type %s\"}}", big);
  cmd(&c, json);
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "at most"));
  cmd(&c, "{\"id\":\"b5\",\"command_type\":\"board\",\"payload\":{}}");
  CHECK(!fleet_start(&f, &c, 0, err, sizeof err) && strstr(err, "no line"));
  cmd(&c, "{\"id\":\"b6\",\"command_type\":\"board\",\"payload\":{\"lines\":[\"move 1 0\",\"move -1 0\"]}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(fleet_console_next(&f, 0, line, sizeof line));
  fleet_cancel(&f);
  CHECK(!fleet_tick(&f, 5, line, sizeof line) && fleet_busy(&f));  // the line out finishes first
  fleet_console_reply(&f, "ok", 10);
  CHECK(!fleet_console_next(&f, 500, line, sizeof line));
  fleet_tick(&f, 500, line, sizeof line);
  CHECK(fleet_take_report(&f, 500, st, sizeof st, res, sizeof res) && !strcmp(st, "failed") && strstr(res, "cancelled"));

  // A long reply is cut, and many long replies never overrun the result.
  char longreply[2000];
  memset(longreply, 'z', sizeof longreply - 1);
  longreply[sizeof longreply - 1] = 0;
  cmd(&c, "{\"id\":\"b7\",\"command_type\":\"board\",\"payload\":{\"lines\":[\"logs 0\",\"logs 1\",\"logs 2\",\"logs 3\",\"logs 4\",\"logs 5\",\"logs 6\",\"logs 7\"],\"gap_ms\":0}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  for (int i = 0; i < 8; i++) {
    CHECK(fleet_console_next(&f, i, line, sizeof line));
    fleet_console_reply(&f, longreply, i);
  }
  CHECK(fleet_take_report(&f, 9, st, sizeof st, res, sizeof res) && strlen(res) < sizeof res - 1);
  cJSON *parsed = cJSON_Parse(res);  // still JSON: the replies that fit, then the note why it stopped
  CHECK(parsed && cJSON_IsArray(cJSON_GetObjectItem(parsed, "replies")) && cJSON_GetArraySize(cJSON_GetObjectItem(parsed, "replies")) >= 4);
  CHECK(!strcmp(st, "failed") && cJSON_IsString(cJSON_GetObjectItem(parsed, "error")));
  cJSON_Delete(parsed);
}

// Starts one run of "Post draft" and brings it to its first `ui` line.
static void running(fleet *f, const char *id) {
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160], json[160];
  ready(f, 0);
  snprintf(json, sizeof json, "{\"id\":\"%s\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Post draft\"}}", id);
  cmd(&c, json);
  CHECK(fleet_start(f, &c, 0, err, sizeof err));
  CHECK(fleet_tick(f, 10, line, sizeof line) && !strcmp(line, "btn run 1"));
  fleet_ui_line(f, RUN, 1000);
  CHECK(fleet_take_report(f, 1000, st, sizeof st, res, sizeof res) && !strcmp(st, "running"));
}

// The final report of a run that ended at `at`, parsed (the caller deletes it).
static cJSON *final_report(fleet *f, uint32_t at, char *st, size_t sn, char *res, size_t rn) {
  char line[48];
  fleet_take_report(f, at, st, sn, res, rn);  // the item's end, still "running" while the answer may come
  fleet_tick(f, at + FLEET_ANSWER_MS, line, sizeof line);
  CHECK(fleet_take_report(f, at + FLEET_ANSWER_MS, st, sn, res, rn));
  CHECK(!fleet_busy(f) && strlen(res) < rn - 1);
  cJSON *r = cJSON_Parse(res);
  CHECK(r != NULL);
  return r;
}

static const char *str_of(const cJSON *o, const char *key) {
  const cJSON *v = cJSON_GetObjectItem(o, key);
  return cJSON_IsString(v) ? v->valuestring : "";
}

// A failed run says why in the app's own words, and how far it got; a run stopped on the phone is not a success.
static void test_failure_text_and_stop(void) {
  fleet f;
  char st[16], res[4096];
  running(&f, "f1");
  fleet_ui_line(&f, "{\"m\":\"acting\",\"p\":\"running\",\"s\":7,\"l\":20,\"t\":\"Tapping Post\"}", 2000);
  fleet_ui_line(&f, "{\"m\":\"failure\",\"p\":\"standby\",\"s\":7,\"l\":20,\"f\":true,\"e\":31,"
                    "\"t\":\"Failed: the \\\"Post\\\" button never showed\"}", 32000);
  cJSON *r = final_report(&f, 32000, st, sizeof st, res, sizeof res);
  const cJSON *it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  CHECK(!strcmp(st, "failed") && !strcmp(str_of(it, "status"), "failed"));
  CHECK(!strcmp(str_of(it, "error"), "Failed: the \"Post\" button never showed"));
  CHECK(!strcmp(str_of(r, "error"), "Failed: the \"Post\" button never showed"));  // the dashboard's error_message
  CHECK(cJSON_GetObjectItem(it, "step")->valueint == 7 && cJSON_GetObjectItem(it, "limit")->valueint == 20);
  CHECK(cJSON_GetObjectItem(it, "seconds")->valueint == 31);
  cJSON_Delete(r);

  // No text with the failure (an app that cut it to fit the line): the board's own words.
  running(&f, "f2");
  fleet_ui_line(&f, FAIL, 5000);
  r = final_report(&f, 5000, st, sizeof st, res, sizeof res);
  it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  CHECK(!strcmp(str_of(it, "error"), "the app reported the task failed"));
  CHECK(cJSON_GetObjectItem(it, "step")->valueint == 2 && cJSON_GetObjectItem(it, "limit")->valueint == 20);  // RUN's
  cJSON_Delete(r);

  // Stopped on the phone: the finish line's mood is idle (the app's Outcome.stopped), not success.
  running(&f, "f3");
  fleet_ui_line(&f, "{\"m\":\"idle\",\"p\":\"standby\",\"s\":2,\"l\":20,\"f\":true,\"e\":9,\"t\":\"Stopped\"}", 9000);
  r = final_report(&f, 9000, st, sizeof st, res, sizeof res);
  it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  CHECK(!strcmp(st, "failed") && !strcmp(str_of(it, "status"), "failed"));
  CHECK(!strcmp(str_of(it, "error"), "stopped on the phone") && !strcmp(str_of(r, "error"), "stopped on the phone"));
  cJSON_Delete(r);

  // A finished run that says nothing of steps has none in its result.
  running(&f, "f4");
  fleet_ui_line(&f, DONE, 4000);
  r = final_report(&f, 4000, st, sizeof st, res, sizeof res);
  it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  CHECK(!strcmp(st, "success") && !cJSON_GetObjectItem(it, "error") && !cJSON_GetObjectItem(r, "log"));
  cJSON_Delete(r);
  fleet_init(&f);
  fleet_link(&f, true, true, 0);
  fleet_picks_line(&f, "[\"A\"]");
  fleet_ui_line(&f, IDLE, 0);
  fleet_cmd c;
  char line[48], err[160];
  cmd(&c, "{\"id\":\"f5\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"A\"}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err) && fleet_tick(&f, 10, line, sizeof line));
  fleet_ui_line(&f, DONE, 100);  // over before a step was shown
  r = final_report(&f, 100, st, sizeof st, res, sizeof res);
  it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  CHECK(!strcmp(st, "success") && !cJSON_GetObjectItem(it, "step") && !cJSON_GetObjectItem(it, "limit"));
  cJSON_Delete(r);
}

// A final report's first intent has this reason code ("": none).
static void check_reason(fleet *f, uint32_t at, const char *want) {
  char st[16], res[4096];
  cJSON *r = final_report(f, at, st, sizeof st, res, sizeof res);
  const cJSON *it = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "intents"), 0);
  if (strcmp(str_of(it, "reason"), want)) printf("reason '%s', wanted '%s'\n", str_of(it, "reason"), want);
  CHECK(!strcmp(str_of(it, "reason"), want));
  CHECK(*want ? strcmp(st, "success") != 0 : !cJSON_GetObjectItem(it, "reason"));
  cJSON_Delete(r);
}

// Why an intent did not end ok, as a code: the app's own (`ui` r), else the board's.
static void test_reason(void) {
  fleet f;
  fleet_cmd c;
  sw_ui u;
  char line[48], st[16], res[4096], err[160];
  // The parser: only [a-z_] up to 23 bytes is a code.
  CHECK(sw_parse("{\"f\":true,\"r\":\"model_unreachable\"}", &u) == SW_PARSE_UI && !strcmp(u.reason, "model_unreachable"));
  CHECK(sw_parse("{\"r\":\"Model Refused\",\"t\":\"x\"}", &u) == SW_PARSE_UI && !u.reason[0] && !strcmp(u.text, "x"));
  CHECK(sw_parse("{\"r\":\"a\\\"b\"}", &u) == SW_PARSE_UI && !u.reason[0]);
  CHECK(sw_parse("{\"r\":\"abcdefghijklmnopqrstuvwxyz\"}", &u) == SW_PARSE_UI && !u.reason[0]);  // too long, not cut
  CHECK(sw_parse("{\"r\":\"abcdefghijklmnopqrstuvw\"}", &u) == SW_PARSE_UI && strlen(u.reason) == 23);
  CHECK(sw_parse("{\"r\":7,\"s\":3}", &u) == SW_PARSE_UI && !u.reason[0] && u.step == 3);
  CHECK(sw_parse("{\"r\":\"\"}", &u) == SW_PARSE_UI && !u.reason[0]);

  // The app's code reaches the result, next to its text.
  running(&f, "r1");
  fleet_ui_line(&f, "{\"m\":\"failure\",\"p\":\"standby\",\"f\":true,\"e\":5,\"t\":\"Failed: no answer\","
                    "\"r\":\"model_unreachable\"}", 5000);
  CHECK(!strcmp(f.items[0].error, "Failed: no answer"));
  check_reason(&f, 5000, "model_unreachable");
  // An invalid code is ignored: the failure is `other`.
  running(&f, "r2");
  fleet_ui_line(&f, "{\"m\":\"failure\",\"p\":\"standby\",\"f\":true,\"r\":\"<b>Bad Code</b>\"}", 5000);
  check_reason(&f, 5000, "other");
  running(&f, "r3");  // an app before `r`
  fleet_ui_line(&f, FAIL, 5000);
  check_reason(&f, 5000, "other");
  running(&f, "r4");  // "ok" does not go with a failure
  fleet_ui_line(&f, "{\"m\":\"failure\",\"p\":\"standby\",\"f\":true,\"r\":\"ok\"}", 5000);
  check_reason(&f, 5000, "other");
  // A run that ended ok has no reason, whatever the app says.
  running(&f, "r5");
  fleet_ui_line(&f, "{\"m\":\"success\",\"p\":\"standby\",\"f\":true,\"r\":\"ok\"}", 5000);
  check_reason(&f, 5000, "");
  running(&f, "r6");
  fleet_ui_line(&f, DONE, 5000);
  check_reason(&f, 5000, "");
  // Stopped on the phone: the board's `stopped` without a code, the app's with one.
  running(&f, "r7");
  fleet_ui_line(&f, "{\"m\":\"idle\",\"p\":\"standby\",\"f\":true,\"t\":\"Stopped\"}", 5000);
  check_reason(&f, 5000, "stopped");
  running(&f, "r8");
  fleet_ui_line(&f, "{\"m\":\"idle\",\"p\":\"standby\",\"f\":true,\"r\":\"screen_lost\"}", 5000);
  check_reason(&f, 5000, "screen_lost");

  // The board's own timeout.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"r9\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\",\"timeout_s\":60}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  for (uint32_t t = 1000; t <= 61000; t += 5000) fleet_ui_line(&f, RUN, t);
  CHECK(fleet_tick(&f, 61000, line, sizeof line) && !strcmp(line, "btn stop"));
  check_reason(&f, 61000, "timeout");
  // The app never started it: not a code of its own.
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  for (uint32_t t = 4000; t <= FLEET_START_MS; t += 4000) fleet_ui_line(&f, IDLE, t);
  fleet_tick(&f, FLEET_START_MS, line, sizeof line);
  check_reason(&f, FLEET_START_MS, "other");
  // Not among the app's picks.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"r10\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Nope\"}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  CHECK(!fleet_tick(&f, 0, line, sizeof line));
  check_reason(&f, 0, "not_offered");
  // Cancelled from the dashboard: the running one and the ones it never got to.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"r11\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"]}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 100);
  fleet_cancel(&f);
  CHECK(fleet_tick(&f, 200, line, sizeof line) && !strcmp(line, "btn stop"));
  CHECK(fleet_take_report(&f, 200, st, sizeof st, res, sizeof res) && !strcmp(st, "failed"));
  cJSON *r = cJSON_Parse(res);
  CHECK(r != NULL);
  const cJSON *its = cJSON_GetObjectItem(r, "intents");
  CHECK(!strcmp(str_of(cJSON_GetArrayItem(its, 0), "reason"), "cancelled"));
  CHECK(!strcmp(str_of(cJSON_GetArrayItem(its, 1), "reason"), "cancelled"));
  cJSON_Delete(r);
  // Skipped after a failure: the failed one has the reason, the skipped one none.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"r12\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Nope\",\"Post draft\"]}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  r = final_report(&f, 0, st, sizeof st, res, sizeof res);
  its = cJSON_GetObjectItem(r, "intents");
  CHECK(!strcmp(str_of(cJSON_GetArrayItem(its, 0), "reason"), "not_offered"));
  CHECK(!strcmp(str_of(cJSON_GetArrayItem(its, 1), "status"), "skipped") && !cJSON_GetObjectItem(cJSON_GetArrayItem(its, 1), "reason"));
  cJSON_Delete(r);
  // Eight failed intents with the longest errors and codes still make a whole result within 4 KB.
  ready(&f, 0);
  cmd(&c, "{\"id\":\"r13\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"A1\",\"A2\",\"A3\",\"A4\",\"A5\",\"A6\",\"A7\",\"A8\"],\"stop_on_failure\":false}}");
  fleet_start(&f, &c, 0, err, sizeof err);
  for (uint32_t t = 0; fleet_busy(&f) && t < 60000 && f.state != FLEET_ANSWER; t += 1000) {
    fleet_ui_line(&f, IDLE, t);
    fleet_tick(&f, t, line, sizeof line);
  }
  r = final_report(&f, 60000, st, sizeof st, res, sizeof res);
  its = cJSON_GetObjectItem(r, "intents");
  CHECK(cJSON_GetArraySize(its) == 8 && !strcmp(str_of(cJSON_GetArrayItem(its, 7), "reason"), "not_offered"));
  cJSON_Delete(r);
}

// The heartbeat's run says where the app is: step, limit, phase, its words, a warning.
static void test_progress(void) {
  fleet f;
  char out[1024];
  running(&f, "p1");
  size_t need = fleet_state_json(&f, 1000, out, sizeof out);
  cJSON *s = cJSON_Parse(out);
  const cJSON *run = cJSON_GetObjectItem(s, "run");
  CHECK(need < sizeof out && run);
  CHECK(cJSON_GetObjectItem(run, "step")->valueint == 2 && cJSON_GetObjectItem(run, "limit")->valueint == 20);
  CHECK(!strcmp(str_of(run, "phase"), "running") && !strcmp(str_of(run, "text"), "Opening Clock"));
  CHECK(!cJSON_GetObjectItem(run, "w") && !strcmp(str_of(run, "state"), "running"));
  cJSON_Delete(s);

  // Paused on a lost link, with words that need escaping.
  fleet_ui_line(&f, "{\"m\":\"dizzy\",\"p\":\"paused\",\"s\":5,\"l\":20,\"t\":\"Say \\\"hi\\\" h\xc3\xa9\",\"w\":\"mirror\"}", 2000);
  fleet_state_json(&f, 2000, out, sizeof out);
  s = cJSON_Parse(out);
  run = cJSON_GetObjectItem(s, "run");
  CHECK(run && cJSON_GetObjectItem(run, "step")->valueint == 5 && !strcmp(str_of(run, "phase"), "paused"));
  CHECK(!strcmp(str_of(run, "text"), "Say \"hi\" h\xc3\xa9") && !strcmp(str_of(run, "w"), "mirror"));
  cJSON_Delete(s);

  // Too small for the progress: it goes first, the rest is the state as before; smaller still is cut, never overrun.
  fleet_state_json(&f, 2000, out, sizeof out);
  size_t with = strlen(out);
  char tight[1024];
  CHECK(with < sizeof tight);
  size_t without = fleet_state_json(&f, 2000, tight, with);  // one byte short of the whole
  s = cJSON_Parse(tight);
  run = cJSON_GetObjectItem(s, "run");
  CHECK(without < with && strlen(tight) == without && run && !cJSON_GetObjectItem(run, "step"));
  CHECK(!cJSON_GetObjectItem(run, "text") && !cJSON_GetObjectItem(run, "w") && cJSON_GetObjectItem(run, "intents"));
  cJSON_Delete(s);
  char small[20];
  CHECK(fleet_state_json(&f, 2000, small, sizeof small) == without && strlen(small) == sizeof small - 1);

  // Not while waiting or starting: the app's last line is not about this intent yet.
  fleet g;
  fleet_cmd c;
  char err[160];
  ready(&g, 0);
  cmd(&c, "{\"id\":\"p2\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Post draft\"}}");
  fleet_start(&g, &c, 0, err, sizeof err);
  fleet_state_json(&g, 0, out, sizeof out);
  CHECK(strstr(out, "\"state\":\"waiting\"") && !strstr(out, "\"phase\""));
}

// The app's `log` lines: kept only during a run, the newest whole lines, on a failed result only, within its cap.
static void test_log_ring(void) {
  static fleet f;
  char st[16], line[64];
  static char res[4096];  // the link's RESULT_CAP
  ready(&f, 0);
  fleet_log_line(&f, "before any run");
  CHECK(f.log_len == 0);  // nothing runs: not kept
  running(&f, "l1");
  fleet_log_line(&f, "step 1: tap \"Post\"");
  fleet_log_line(&f, "two\nlines\rin one");  // a line stays one line
  fleet_log_line(&f, "");
  CHECK(!strcmp(f.log, "step 1: tap \"Post\"\ntwo lines in one\n"));
  for (int i = 0; i < 200; i++) {  // far more than the ring holds
    snprintf(line, sizeof line, "line %03d of the app's debug log, h\xc3\xa9", i);
    fleet_log_line(&f, line);
  }
  CHECK(f.log_len <= FLEET_LOG_MAX && strlen(f.log) == f.log_len && f.log[f.log_len - 1] == '\n');
  CHECK(!strncmp(f.log, "line ", 5) && strstr(f.log, "line 199 of") && !strstr(f.log, "step 1"));  // whole lines, newest
  size_t kept = f.log_len;
  fleet_ui_line(&f, "{\"m\":\"failure\",\"p\":\"standby\",\"f\":true,\"t\":\"Failed: no Post button\"}", 3000);
  fleet_log_line(&f, "run ended: failed");  // the app's last words come after the finish
  CHECK(f.log_len <= FLEET_LOG_MAX && f.log_len != kept);
  cJSON *r = final_report(&f, 3000, st, sizeof st, res, sizeof res);
  const char *log = str_of(r, "log");
  size_t len = strlen(log);
  CHECK(!strcmp(st, "failed") && len > 1500);  // all of the ring: this result has the room
  CHECK(!strncmp(log, "line ", 5) && len >= 18 && !strcmp(log + len - 18, "run ended: failed\n"));
  cJSON_Delete(r);
  fleet_log_line(&f, "after the run");
  CHECK(!strstr(f.log, "after the run"));

  // A long line is cut on a whole character.
  running(&f, "l2");
  CHECK(f.log_len == 0);  // a new run starts with an empty ring
  char big[400];
  memset(big, 'x', sizeof big);
  memcpy(big + FLEET_LOG_LINE - 1, "\xc3\xa9", 2);
  big[sizeof big - 1] = 0;
  fleet_log_line(&f, big);
  CHECK(f.log_len == FLEET_LOG_LINE && f.log[FLEET_LOG_LINE - 2] == 'x' && f.log[FLEET_LOG_LINE - 1] == '\n');

  // A result with little room left takes only the newest whole lines; with none, no log; always JSON within the cap.
  for (int i = 0; i < 40; i++) {
    snprintf(line, sizeof line, "tail %02d \"quoted\" \\ back", i);
    fleet_log_line(&f, line);
  }
  fleet_ui_line(&f, FAIL, 2000);
  fleet g = f;
  char mid[400];
  r = final_report(&g, 2000, st, sizeof st, mid, sizeof mid);
  log = str_of(r, "log");
  len = strlen(log);
  CHECK(!strcmp(st, "failed") && len > 0 && len < 300 && !strncmp(log, "tail ", 5));
  CHECK(len >= 24 && !strcmp(log + len - 24, "tail 39 \"quoted\" \\ back\n"));
  CHECK(!strcmp(str_of(r, "error"), "the app reported the task failed"));
  cJSON_Delete(r);
  g = f;
  g.log_len = 0;
  r = final_report(&g, 2000, st, sizeof st, res, sizeof res);  // the same result without a log: how long it is
  cJSON_Delete(r);
  size_t bare = strlen(res);
  g = f;
  char tiny[400];
  CHECK(bare + 16 < sizeof tiny);
  r = final_report(&g, 2000, st, sizeof st, tiny, bare + 16);  // room for the key, not for a line
  CHECK(r && !cJSON_GetObjectItem(r, "log") && cJSON_GetObjectItem(r, "error"));
  cJSON_Delete(r);

  // A success carries no log, and neither does a console command.
  running(&f, "l3");
  fleet_log_line(&f, "all fine");
  fleet_ui_line(&f, DONE, 2000);
  r = final_report(&f, 2000, st, sizeof st, res, sizeof res);
  CHECK(!strcmp(st, "success") && !cJSON_GetObjectItem(r, "log"));
  cJSON_Delete(r);
  fleet_cmd c;
  char err[160];
  cmd(&c, "{\"id\":\"l4\",\"command_type\":\"board\",\"payload\":{\"line\":\"ping\"}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  fleet_log_line(&f, "during a console command");
  CHECK(!fleet_running(&f));  // nor does the click guard work then
  CHECK(!strstr(f.log, "console command"));
}

// Between two intents (and right after a command ended) `btn run` waits until the app has been idle and sending its
// state, without a break, for FLEET_SETTLE_MS: right after a run the app says idle but lets a press go.
static void test_settle(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  const char *two = "{\"id\":\"s1\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"],"
                    "\"stop_on_failure\":false}}";
  // A quiet moment (`ui off`) starts the settle again.
  ready(&f, 0);
  cmd(&c, two);
  fleet_start(&f, &c, 0, err, sizeof err);
  CHECK(fleet_tick(&f, 0, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 1000);
  CHECK(f.cur == 1 && f.state == FLEET_WAIT_IDLE);
  CHECK(!fleet_tick(&f, 3000, line, sizeof line));
  fleet_ui_line(&f, "off", 3500);  // (`ui off` drops the picks: the app sends them again)
  CHECK(!fleet_tick(&f, 3600, line, sizeof line));
  fleet_ui_line(&f, IDLE, 4000);
  CHECK(fleet_picks_line(&f, "[\"Morning feed\",\"Post draft\",\"Like 5 posts\"]") == 3);
  live_idle(&f, 9000, 1000 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 1000 + FLEET_SETTLE_MS, line, sizeof line));  // idle since 4000 only
  live_idle(&f, 1000 + FLEET_SETTLE_MS, 4000 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 4000 + FLEET_SETTLE_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, 4000 + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 1"));

  // A run line in between (something else ran on the phone) starts it again.
  ready(&f, 0);
  cmd(&c, two);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 1000);
  fleet_ui_line(&f, IDLE, 2000);
  fleet_ui_line(&f, RUN, 6000);
  live_idle(&f, 7000, 1000 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 1000 + FLEET_SETTLE_MS, line, sizeof line));
  live_idle(&f, 1000 + FLEET_SETTLE_MS, 7000 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 7000 + FLEET_SETTLE_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, 7000 + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 1"));

  // The app went quiet between two ticks (no `ui` line for longer than SW_STALE_MS): the line that brings it back
  // starts the settle, even though no tick saw it gone.
  ready(&f, 0);
  cmd(&c, two);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 1000);
  fleet_ui_line(&f, IDLE, 1000 + SW_STALE_MS + 2000);
  uint32_t back = 1000 + SW_STALE_MS + 2000;
  live_idle(&f, back + 5000, back + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, back + FLEET_SETTLE_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, back + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 1"));

  // Never settled: FLEET_IDLE_WAIT_MS from when the wait began still ends it, with today's words.
  ready(&f, 0);
  cmd(&c, two);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 1000);
  for (uint32_t t = 2000; t <= 1000 + FLEET_IDLE_WAIT_MS; t += 2000) {
    fleet_ui_line(&f, t % 4000 ? "off" : IDLE, t);  // a quiet moment every 4 s
    CHECK(!fleet_tick(&f, t, line, sizeof line));
  }
  fleet_ui_line(&f, IDLE, 1000 + FLEET_IDLE_WAIT_MS);
  CHECK(!fleet_tick(&f, 1000 + FLEET_IDLE_WAIT_MS, line, sizeof line));
  CHECK(f.items[1].state == FLEET_FAILED && !strcmp(f.items[1].error, "the phone stayed busy with another task"));

  // A ready first intent goes at once, even when the app only just became idle...
  ready(&f, 0);
  cmd(&c, "{\"id\":\"s2\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"}}");
  fleet_start(&f, &c, 10, err, sizeof err);
  CHECK(fleet_tick(&f, 10, line, sizeof line) && !strcmp(line, "btn run 0"));
  // ... but right after the last command ended it settles first too.
  fleet_ui_line(&f, RUN, 100);
  fleet_ui_line(&f, DONE, 1000);
  fleet_tick(&f, 1000 + FLEET_ANSWER_MS, line, sizeof line);
  CHECK(fleet_take_report(&f, 3500, st, sizeof st, res, sizeof res) && !strcmp(st, "success") && !fleet_busy(&f));
  fleet_start(&f, &c, 3600, err, sizeof err);
  CHECK(!fleet_tick(&f, 3600, line, sizeof line));
  live_idle(&f, 6000, 1000 + FLEET_SETTLE_MS);
  CHECK(!fleet_tick(&f, 1000 + FLEET_SETTLE_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, 1000 + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
  uint32_t p = 1000 + FLEET_SETTLE_MS, end = p + 3500;  // pressed; the report
  fleet_ui_line(&f, RUN, p + 500);
  fleet_ui_line(&f, DONE, p + 1000);
  fleet_tick(&f, p + 1000 + FLEET_ANSWER_MS, line, sizeof line);
  CHECK(fleet_take_report(&f, end, st, sizeof st, res, sizeof res) && !strcmp(st, "success"));
  // A command that comes later than FLEET_SETTLE_MS after the last one ended goes at once.
  fleet_ui_line(&f, RUN, end + 500);  // the phone ran something of its own...
  live_idle(&f, end + 1500, end + FLEET_SETTLE_MS);
  fleet_start(&f, &c, end + FLEET_SETTLE_MS, err, sizeof err);  // ... and the app was idle again, ready
  CHECK(fleet_tick(&f, end + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
}

// `btn run` that the app let go: pressed once more after FLEET_START_RETRY_MS, never twice, never when it ran.
static void test_resend(void) {
  fleet f;
  fleet_cmd c;
  char line[48], err[160];
  const char *one = "{\"id\":\"r1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\"}}";
  ready(&f, 0);
  cmd(&c, one);
  fleet_start(&f, &c, 0, err, sizeof err);
  CHECK(fleet_tick(&f, 0, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, IDLE, 5000);
  fleet_ui_line(&f, IDLE, 10000);
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS - 1, line, sizeof line));
  CHECK(fleet_tick(&f, FLEET_START_RETRY_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS + 1, line, sizeof line));  // once only
  for (uint32_t t = 20000; t < FLEET_START_MS; t += 5000) {
    fleet_ui_line(&f, IDLE, t);
    CHECK(!fleet_tick(&f, t, line, sizeof line));
  }
  CHECK(!fleet_tick(&f, FLEET_START_MS - 1, line, sizeof line) && f.state == FLEET_STARTING);
  CHECK(!fleet_tick(&f, FLEET_START_MS, line, sizeof line));  // FLEET_START_MS after the first press: as before
  CHECK(f.items[0].state == FLEET_FAILED && strstr(f.items[0].error, "did not start"));

  // The resend taken late: a normal start, and no more presses while it runs.
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, IDLE, 10000);
  CHECK(fleet_tick(&f, FLEET_START_RETRY_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, RUN, 20000);
  CHECK(f.state == FLEET_RUNNING && f.items[0].state == FLEET_ITEM_RUNNING && f.items[0].started_at == 20000);
  CHECK(fleet_running(&f));
  for (uint32_t t = 25000; t <= 2 * FLEET_START_MS; t += 5000) {
    fleet_ui_line(&f, RUN, t);
    CHECK(!fleet_tick(&f, t, line, sizeof line));
  }
  CHECK(f.state == FLEET_RUNNING);

  // The run started and ended before the retry time: it was not ignored, nothing is pressed again.
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  fleet_ui_line(&f, RUN, 1000);
  fleet_ui_line(&f, FAIL, 2000);
  fleet_ui_line(&f, IDLE, 10000);
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS, line, sizeof line));
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS + 5000, line, sizeof line));
  CHECK(f.items[0].state == FLEET_FAILED && strstr(f.items[0].error, "reported the task failed"));

  // Not while the app is quiet: it goes once the app is back (still before FLEET_START_MS).
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS, line, sizeof line));  // no `ui` line since 0: SW_STALE_MS gone
  fleet_ui_line(&f, IDLE, FLEET_START_RETRY_MS + 1000);
  CHECK(fleet_tick(&f, FLEET_START_RETRY_MS + 1000, line, sizeof line) && !strcmp(line, "btn run 0"));

  // The pick is gone by the resend: it fails as when it is not offered at the first press.
  ready(&f, 0);
  fleet_start(&f, &c, 0, err, sizeof err);
  fleet_tick(&f, 0, line, sizeof line);
  CHECK(fleet_picks_line(&f, "[\"Post draft\",\"Like 5 posts\"]") == 2);
  fleet_ui_line(&f, IDLE, 10000);
  CHECK(!fleet_tick(&f, FLEET_START_RETRY_MS, line, sizeof line));
  CHECK(f.items[0].state == FLEET_FAILED && strstr(f.items[0].error, "not among") && !strcmp(f.items[0].reason, "not_offered"));
}

// PB5 2026-12-22, command a455ce19: three times "TT_watch_like", stop_on_failure false, timeout_s 1800. The first
// timed out; the app wrapped up (a quiet moment), said idle, and let the second's `btn run` go.
static void test_a455ce19(void) {
  fleet f;
  fleet_cmd c;
  char line[48], st[16], res[1024], err[160];
  fleet_init(&f);
  fleet_link(&f, true, true, 0);
  CHECK(fleet_picks_line(&f, "[\"TT_watch_like\",\"Other\"]") == 2);
  fleet_ui_line(&f, IDLE, 0);
  cmd(&c, "{\"id\":\"a455ce19\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"TT_watch_like\",\"TT_watch_like\","
          "\"TT_watch_like\"],\"stop_on_failure\":false,\"timeout_s\":1800}}");
  CHECK(fleet_start(&f, &c, 0, err, sizeof err));
  CHECK(fleet_tick(&f, 0, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, RUN, 1000);
  uint32_t t = 1000 + 1800000;  // the timeout; the app's last `ui` line came 15 s before it
  for (uint32_t u = 6000; u <= t - 14000; u += 5000) { fleet_ui_line(&f, RUN, u); CHECK(!fleet_tick(&f, u, line, sizeof line)); }
  CHECK(fleet_tick(&f, t, line, sizeof line) && !strcmp(line, "btn stop"));
  CHECK(!strcmp(f.items[0].reason, "timeout") && f.cur == 1);
  const char *why;
  CHECK(!fleet_tick(&f, t + 1000, line, sizeof line));  // quiet: not_ready "the iOS app sends no run state"
  fleet_ready(&f, t + 1000, &why);
  CHECK(strstr(why, "no run state"));
  fleet_ui_line(&f, IDLE, t + 2000);  // idle, but not yet taking runs
  CHECK(!fleet_tick(&f, t + FLEET_GAP_MS, line, sizeof line));  // v12 pressed here, and the press was let go
  live_idle(&f, t + 7000, t + 2000 + FLEET_SETTLE_MS);
  CHECK(fleet_tick(&f, t + 2000 + FLEET_SETTLE_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
  uint32_t pressed = t + 2000 + FLEET_SETTLE_MS;
  fleet_ui_line(&f, IDLE, pressed + 5000);  // let go again
  fleet_ui_line(&f, IDLE, pressed + 10000);
  CHECK(fleet_tick(&f, pressed + FLEET_START_RETRY_MS, line, sizeof line) && !strcmp(line, "btn run 0"));
  fleet_ui_line(&f, RUN, pressed + FLEET_START_RETRY_MS + 1000);
  CHECK(f.state == FLEET_RUNNING && f.cur == 1 && f.items[1].state == FLEET_ITEM_RUNNING);
  fleet_take_report(&f, pressed + 17000, st, sizeof st, res, sizeof res);
  CHECK(!strcmp(st, "running"));
}

// ---- a lost finish line (fleet link v15) ----

// The finish lines as the app sends them: a run's last state with mood, text and `f` changed, so `p` stays `running`.
static const char *APP_DONE = "{\"m\":\"success\",\"p\":\"running\",\"s\":9,\"l\":20,\"t\":\"Done\",\"f\":true,\"e\":42}";
static const char *APP_FAIL = "{\"m\":\"failure\",\"p\":\"running\",\"s\":9,\"l\":20,\"t\":\"No button\",\"f\":true,\"e\":42}";
static const char *APP_STOP = "{\"m\":\"idle\",\"p\":\"running\",\"s\":9,\"l\":20,\"t\":\"Stopped\",\"f\":true,\"e\":42}";

// A command started at 0 and its first intent seen running at 1000.
static void lost_start(fleet *f, const char *json) {
  fleet_cmd c;
  char line[48], err[160], st[16], res[1024];
  ready(f, 0);
  cmd(&c, json);
  CHECK(fleet_start(f, &c, 0, err, sizeof err));
  CHECK(fleet_tick(f, 0, line, sizeof line) && !strcmp(line, "btn run 0"));
  CHECK(fleet_ui_line(f, RUN, 1000));
  CHECK(f->state == FLEET_RUNNING);
  fleet_take_report(f, 1000, st, sizeof st, res, sizeof res);
}

// loop() from `from` up to (not at) `to`, every 100 ms, with the app repeating `ui` every 5 s from `from` (NULL:
// silent). True if the board sent the app a line; it stops there, or when the running item ended, with the time in *at.
static bool drive(fleet *f, const char *ui, uint32_t from, uint32_t to, char *line, size_t n, uint32_t *at) {
  uint8_t was = f->state, cur = f->cur;
  for (uint32_t t = from; (int32_t)(to - t) > 0; t += 100) {
    *at = t;
    if (ui && (uint32_t)(t - from) % 5000 == 0) CHECK(fleet_ui_line(f, ui, t));
    if (fleet_tick(f, t, line, n)) return true;
    if (f->state != was || f->cur != cur) return false;
  }
  *at = to;
  return false;
}

static const char *ONE = "{\"id\":\"l1\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\",\"timeout_s\":60}}";

// PB5 2026-12-21, command c863b785: the app ended the run by itself after 1206 s and sent its answer; the finish line
// never took effect on the board, which waited for its 1800 s limit, sent `btn stop` and called the run failed.
static void test_c863b785(void) {
  fleet f;
  char line[48], st[16], res[1024];
  uint32_t at, end = 1000 + 1206200;
  lost_start(&f, "{\"id\":\"c863b785\",\"command_type\":\"run_intent\",\"payload\":{\"name\":\"Morning feed\",\"timeout_s\":1800}}");
  CHECK(!drive(&f, RUN, 6000, end, line, sizeof line, &at) && at == end);
  fleet_answer_line(&f, "75 posts checked and engaged with on TikTok For You feed.", false);
  uint32_t idle = end + 4000;  // the app's next refresh: plain idle, and nothing else from now on
  CHECK(!drive(&f, IDLE, idle, end + 600000, line, sizeof line, &at));  // no `btn stop`
  CHECK(f.state == FLEET_ANSWER && f.items[0].state == FLEET_OK);
  CHECK(at == idle + 10000 && at - end <= 15000);  // the third idle line, not the limit ten minutes later
  CHECK(f.items[0].seconds == (idle - 1000) / 1000);  // to the first idle line
  CHECK(f.items[0].step == 2 && f.items[0].limit == 20);
  CHECK(!fleet_tick(&f, at + FLEET_ANSWER_MS, line, sizeof line));
  CHECK(fleet_take_report(&f, at + FLEET_ANSWER_MS, st, sizeof st, res, sizeof res));
  CHECK(!strcmp(st, "success") && strstr(res, "\"answer\":\"75 posts checked and engaged with on TikTok For You feed.\""));
  CHECK(!strstr(res, "\"error\"") && !strstr(res, "\"reason\""));
  CHECK(!fleet_busy(&f));
}

static void test_lost_finish(void) {
  fleet f;
  char line[48], st[16], res[1024];
  uint32_t at;

  // No answer: how it ended is not known, so it is not called a success.
  lost_start(&f, ONE);
  CHECK(!drive(&f, IDLE, 6000, 50000, line, sizeof line, &at));
  CHECK(at == 16000 && f.items[0].state == FLEET_FAILED && !strcmp(f.items[0].reason, "other"));
  CHECK(!strcmp(f.items[0].error, "the app went idle without reporting how the run ended"));
  CHECK(!fleet_tick(&f, at + FLEET_ANSWER_MS, line, sizeof line));
  CHECK(fleet_take_report(&f, at + FLEET_ANSWER_MS, st, sizeof st, res, sizeof res) && !strcmp(st, "failed"));
  CHECK(strstr(res, "went idle without reporting") && strstr(res, "\"reason\":\"other\""));

  // A blip of one or two idle lines, with or without an answer, ends nothing; each run line starts the count again.
  lost_start(&f, ONE);
  fleet_answer_line(&f, "early", false);
  for (uint32_t t = 2000; t < 47000; t += 15000) {
    CHECK(!drive(&f, IDLE, t, t + 9900, line, sizeof line, &at) && f.state == FLEET_RUNNING);
    CHECK(!drive(&f, RUN, t + 9900, t + 15000, line, sizeof line, &at) && f.state == FLEET_RUNNING);
  }
  CHECK(fleet_ui_line(&f, APP_DONE, 47000));
  CHECK(f.items[0].state == FLEET_OK && f.items[0].seconds == 42);

  // A paused run or one that waits for help is not idle.
  lost_start(&f, ONE);
  CHECK(!drive(&f, HELP, 2000, 20000, line, sizeof line, &at) && f.state == FLEET_RUNNING);
  CHECK(!drive(&f, "{\"m\":\"idle\",\"p\":\"paused\",\"s\":3,\"l\":20}", 20000, 50000, line, sizeof line, &at));
  CHECK(f.state == FLEET_RUNNING);

  // The answer alone ends nothing: the finish line may still come, and it says how long the run took.
  lost_start(&f, ONE);
  fleet_answer_line(&f, "done it", false);
  CHECK(!drive(&f, NULL, 1100, 5000, line, sizeof line, &at) && f.state == FLEET_RUNNING);
  CHECK(fleet_ui_line(&f, APP_DONE, 5000));
  CHECK(f.items[0].state == FLEET_OK && f.items[0].seconds == 42 && f.items[0].step == 9);

  // The app's finish lines end the run at once, also after an idle line; the outcome is theirs.
  lost_start(&f, ONE);
  fleet_ui_line(&f, IDLE, 2000);
  fleet_ui_line(&f, APP_FAIL, 3000);
  CHECK(f.items[0].state == FLEET_FAILED && !strcmp(f.items[0].error, "No button"));
  lost_start(&f, ONE);
  fleet_ui_line(&f, APP_STOP, 3000);
  CHECK(f.items[0].state == FLEET_FAILED && !strcmp(f.items[0].reason, "stopped"));

  // One idle line, then silence: the stale path, as before. Silence is not idleness.
  lost_start(&f, ONE);
  fleet_ui_line(&f, IDLE, 2000);
  CHECK(!drive(&f, NULL, 2100, 50000, line, sizeof line, &at));
  CHECK(at == 2000 + SW_STALE_MS && strstr(f.items[0].error, "stopped sending updates"));
  // Idle on both sides of a silence longer than that, with no tick between: the count starts at the second.
  lost_start(&f, ONE);
  fleet_ui_line(&f, IDLE, 2000);
  fleet_ui_line(&f, IDLE, 2000 + SW_STALE_MS);
  CHECK(!fleet_tick(&f, 2000 + SW_STALE_MS, line, sizeof line) && f.state == FLEET_RUNNING);

  // Between the press and the first run line idle is normal: pressed again at 15 s, "did not start" at 30 s, as before.
  fleet_cmd c;
  char err[160];
  ready(&f, 0);
  cmd(&c, ONE);
  CHECK(fleet_start(&f, &c, 0, err, sizeof err) && fleet_tick(&f, 0, line, sizeof line));
  CHECK(drive(&f, IDLE, 100, 29000, line, sizeof line, &at));
  CHECK(at == FLEET_START_RETRY_MS && !strcmp(line, "btn run 0") && f.state == FLEET_STARTING);
  CHECK(!drive(&f, IDLE, at + 100, 29000, line, sizeof line, &at) && f.state == FLEET_STARTING);
  fleet_ui_line(&f, RUN, 29000);  // 29 s of idle before it do not count against the run
  CHECK(!fleet_tick(&f, 29000, line, sizeof line) && f.state == FLEET_RUNNING);
  fleet_ui_line(&f, IDLE, 30000);
  CHECK(!fleet_tick(&f, 30000, line, sizeof line) && f.state == FLEET_RUNNING);

  // millis() wraps while the app is idle.
  lost_start(&f, ONE);
  uint32_t base = 0u - 5000u;
  fleet_ui_line(&f, RUN, base - 1000);
  f.items[0].started_at = base - 1000;
  CHECK(!drive(&f, IDLE, base, 40000, line, sizeof line, &at));
  CHECK(at == base + 10000 && f.items[0].state == FLEET_FAILED && f.items[0].seconds == 1);
}

// The limit (61000 here) while the app already says idle: the end of the run decides, not the limit.
static void test_lost_finish_limit(void) {
  fleet f;
  char line[48];
  uint32_t at;
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 58000, line, sizeof line, &at));
  fleet_answer_line(&f, "done it", false);
  CHECK(!drive(&f, IDLE, 58000, 90000, line, sizeof line, &at));  // no `btn stop` to an idle app
  CHECK(at == 68000 && f.items[0].state == FLEET_OK);

  // The app runs on after all: the limit holds at once.
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 58000, line, sizeof line, &at));
  CHECK(!drive(&f, IDLE, 58000, 62000, line, sizeof line, &at) && f.state == FLEET_RUNNING);
  CHECK(drive(&f, RUN, 62000, 90000, line, sizeof line, &at));
  CHECK(at == 62000 && !strcmp(line, "btn stop") && !strcmp(f.items[0].reason, "timeout"));

  // Cancelled while it waits: as any running intent.
  lost_start(&f, ONE);
  CHECK(!drive(&f, IDLE, 6000, 9000, line, sizeof line, &at));
  fleet_cancel(&f);
  CHECK(fleet_tick(&f, 9000, line, sizeof line) && !strcmp(line, "btn stop") && !strcmp(f.items[0].reason, "cancelled"));
}

// The finish line lost and the app silent soon after (suspended, or its `ui` lines lost too): its answer still says the
// run was done.
static void test_lost_finish_quiet(void) {
  fleet f;
  char line[48], st[16], res[1024];
  uint32_t at;
  for (int idles = 0; idles <= 2; idles++) {
    for (int answered = 0; answered <= 1; answered++) {
      lost_start(&f, ONE);
      CHECK(!drive(&f, RUN, 6000, 12000, line, sizeof line, &at));  // the last run line at 11000
      if (answered) fleet_answer_line(&f, "done it", false);
      uint32_t last = 11000;
      for (int i = 0; i < idles; i++) CHECK(fleet_ui_line(&f, IDLE, last = 15000 + 5000 * i));
      CHECK(!drive(&f, NULL, last + 100, 60000, line, sizeof line, &at));
      CHECK(at == last + SW_STALE_MS && f.state == FLEET_ANSWER);
      fleet_tick(&f, at + FLEET_ANSWER_MS, line, sizeof line);
      CHECK(fleet_take_report(&f, at + FLEET_ANSWER_MS, st, sizeof st, res, sizeof res));
      if (answered) {
        CHECK(f.items[0].state == FLEET_OK && !strcmp(st, "success"));
        CHECK(strstr(res, "\"answer\":\"done it\"") && !strstr(res, "\"error\""));
        CHECK(f.items[0].seconds == (idles ? 14 : 10));  // to the first idle line, else the last line; not the silence
      } else {
        CHECK(f.items[0].state == FLEET_FAILED && !strcmp(st, "failed") && strstr(res, "stopped sending updates"));
        CHECK(!strcmp(f.items[0].reason, "other"));
      }
    }
  }
  // In a series the rest is not skipped for it.
  lost_start(&f, "{\"id\":\"l5\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"]}}");
  fleet_answer_line(&f, "first", false);
  CHECK(!drive(&f, NULL, 1100, 60000, line, sizeof line, &at));
  CHECK(at == 1000 + SW_STALE_MS && f.items[0].state == FLEET_OK && f.cur == 1 && f.state == FLEET_WAIT_IDLE);
}

// The limit (61000) between the answer and the app's first idle line: the run was done in time.
static void test_lost_finish_answer_limit(void) {
  fleet f;
  char line[48];
  uint32_t at;
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 60000, line, sizeof line, &at));
  fleet_answer_line(&f, "done it", false);
  CHECK(!drive(&f, NULL, 60000, 62000, line, sizeof line, &at) && f.state == FLEET_RUNNING);
  CHECK(!drive(&f, IDLE, 62000, 90000, line, sizeof line, &at));  // no `btn stop`
  CHECK(at == 72000 && f.items[0].state == FLEET_OK && f.items[0].seconds == 61);

  // The finish line itself, late: it still decides.
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 60000, line, sizeof line, &at));
  fleet_answer_line(&f, "done it", false);
  CHECK(!drive(&f, NULL, 60000, 63000, line, sizeof line, &at));
  fleet_ui_line(&f, APP_DONE, 63000);
  CHECK(f.items[0].state == FLEET_OK && f.items[0].seconds == 42);

  // Silence after the answer, over the limit; also with a last idle line so late that the grace is over by then.
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 60000, line, sizeof line, &at));
  fleet_answer_line(&f, "done it", false);
  fleet_ui_line(&f, RUN, 60900);
  CHECK(!drive(&f, NULL, 61000, 99000, line, sizeof line, &at));
  CHECK(at == 60900 + SW_STALE_MS && f.items[0].state == FLEET_OK);
  lost_start(&f, ONE);
  CHECK(!drive(&f, RUN, 6000, 60000, line, sizeof line, &at));
  fleet_answer_line(&f, "done it", false);
  fleet_ui_line(&f, IDLE, 70000);
  CHECK(!drive(&f, NULL, 70000, 99000, line, sizeof line, &at));
  CHECK(at == 70000 + SW_STALE_MS && f.items[0].state == FLEET_OK && f.items[0].seconds == 69);

  // Run lines that go on after an answer: the limit holds, only later.
  lost_start(&f, ONE);
  fleet_answer_line(&f, "early", false);
  CHECK(drive(&f, RUN, 6000, 120000, line, sizeof line, &at));
  CHECK(at == 61000 + FLEET_ANSWERED_MS && !strcmp(line, "btn stop") && !strcmp(f.items[0].reason, "timeout"));
}

static void test_lost_finish_series(void) {
  fleet f;
  char line[48], st[16], res[1024];
  uint32_t at;
  // The first ends by its answer; the second is pressed after the settle, counted from the first idle line.
  lost_start(&f, "{\"id\":\"l2\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"]}}");
  fleet_answer_line(&f, "first", false);
  CHECK(!drive(&f, IDLE, 6000, 60000, line, sizeof line, &at));
  CHECK(at == 16000 && f.items[0].state == FLEET_OK && f.cur == 1 && f.state == FLEET_WAIT_IDLE);
  fleet_ui_line(&f, APP_DONE, 16100);  // the finish line after all: the second has not begun
  CHECK(f.state == FLEET_WAIT_IDLE && f.items[1].state == FLEET_PENDING);
  fleet_ui_line(&f, IDLE, 16200);
  CHECK(drive(&f, IDLE, 21000, 60000, line, sizeof line, &at));
  CHECK(at == 6000 + FLEET_SETTLE_MS && !strcmp(line, "btn run 1"));
  // The first's answer is not the second's: without one of its own the second did not end well.
  fleet_ui_line(&f, RUN, 27000);
  CHECK(!drive(&f, IDLE, 32000, 60000, line, sizeof line, &at));
  CHECK(at == 42000 && f.items[1].state == FLEET_FAILED);
  fleet_tick(&f, at + FLEET_ANSWER_MS, line, sizeof line);
  CHECK(fleet_take_report(&f, at + FLEET_ANSWER_MS, st, sizeof st, res, sizeof res) && !strcmp(st, "failed"));
  CHECK(!strstr(res, "\"answer\""));

  // Without an answer it counts as a failure: stop_on_failure (the default) skips the rest, false goes on.
  lost_start(&f, "{\"id\":\"l3\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"]}}");
  CHECK(!drive(&f, IDLE, 6000, 60000, line, sizeof line, &at));
  CHECK(f.items[0].state == FLEET_FAILED && f.items[1].state == FLEET_SKIPPED && f.state == FLEET_ANSWER);
  fleet_ui_line(&f, APP_DONE, at + 100);  // too late to change it
  CHECK(f.items[0].state == FLEET_FAILED && f.state == FLEET_ANSWER);
  lost_start(&f, "{\"id\":\"l4\",\"command_type\":\"run_intents\",\"payload\":{\"names\":[\"Morning feed\",\"Post draft\"],"
                 "\"stop_on_failure\":false}}");
  CHECK(!drive(&f, IDLE, 6000, 60000, line, sizeof line, &at));
  CHECK(f.items[0].state == FLEET_FAILED && f.cur == 1 && f.state == FLEET_WAIT_IDLE);
}

int main(void) {
  test_parse();
  test_ready_reasons();
  test_run_one();
  test_series_and_failure();
  test_timeouts();
  test_cancel_and_stop();
  test_json();
  test_console();
  test_console_wait();
  test_failure_text_and_stop();
  test_reason();
  test_progress();
  test_log_ring();
  test_settle();
  test_resend();
  test_a455ce19();
  test_c863b785();
  test_lost_finish();
  test_lost_finish_limit();
  test_lost_finish_quiet();
  test_lost_finish_answer_limit();
  test_lost_finish_series();
  if (fails) { printf("%d fleet checks failed\n", fails); return 1; }
  puts("fleet: all tests passed");
  return 0;
}
