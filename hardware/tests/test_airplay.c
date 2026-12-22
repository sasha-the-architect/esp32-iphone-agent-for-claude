// Host tests for the AirPlay receiver's answers (src/airplay/handlers.c): GET /info with audio on and off
// (`apaudio`), and the log lines that tell what a mirroring session was. The crypto, the sockets and the mirror task
// are stand-ins; the bodies and the plists are the real ones.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "mdns.h"
#include "../hid_bridge/src/airplay/ap_internal.h"
#include "../hid_bridge/src/bplist/bplist.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- stand-ins ----
airplay_cfg ap_cfg;
uint8_t ap_pk[32];
static char logged[4096];  // every ap_log line, '\n' after each
static size_t longest;     // of them
void ap_log(const char *fmt, ...) {
  char line[400];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (strlen(line) > longest) longest = strlen(line);
  size_t o = strlen(logged);
  snprintf(logged + o, sizeof logged - o, "%s\n", line);
}
esp_err_t mdns_init(void) { return ESP_OK; }
esp_err_t mdns_hostname_set(const char *name) { (void)name; return ESP_OK; }
esp_err_t mdns_instance_name_set(const char *name) { (void)name; return ESP_OK; }
esp_err_t mdns_service_add(const char *i, const char *t, const char *p, uint16_t port, mdns_txt_item_t *x, size_t n) {
  (void)i, (void)t, (void)p, (void)port, (void)x, (void)n;
  return ESP_OK;
}
const char *net_hostname(void) { return "iphone-agent-1a2b"; }
void ap_sha512(const void *a, size_t an, const void *b, size_t bn, uint8_t out[64]) { (void)a, (void)an, (void)b, (void)bn; memset(out, 0, 64); }
bool ap_pair_verify1(ap_pairing *p, const uint8_t e[32], const uint8_t d[32], uint8_t out[96]) { (void)p, (void)e, (void)d, (void)out; return true; }
bool ap_pair_verify2(ap_pairing *p, const uint8_t sig[64]) { (void)p, (void)sig; return true; }
int fairplay_setup(const uint8_t req[16], uint8_t res[142]) { (void)req, (void)res; return 0; }
int fairplay_handshake(uint8_t k[164], const uint8_t req[164], uint8_t res[32]) { (void)k, (void)req, (void)res; return 0; }
void fairplay_decrypt(const uint8_t k[164], const uint8_t in[72], uint8_t out[16]) { (void)k, (void)in; memset(out, 7, 16); }
static int audio_ct;  // of the last audio stream set up
bool ap_mirror_start(const uint8_t k[16], uint64_t id, uint32_t ip, uint16_t port) { (void)k, (void)id, (void)ip, (void)port; return true; }
void ap_mirror_stop(void) {}
void ap_mirror_audio(const uint8_t k[16], const uint8_t iv[16], int ct) { (void)k, (void)iv; audio_ct = ct; }
void ap_mirror_audio_end(void) {}
void ap_mirror_set_volume(float db) { (void)db; }
static int64_t clock_ms;
static uint32_t frames;
int64_t ap_now_ms(void) { return clock_ms; }
uint32_t ap_mirror_frames(void) { return frames; }
// as rtsp.c
const char *ap_header(const ap_req *r, const char *name) {
  for (int i = 0; i < r->nhdr; i++) if (!strcasecmp(r->names[i], name)) return r->vals[i];
  return NULL;
}
void ap_resp_header(ap_resp *r, const char *name, const char *val) {
  int n = snprintf(r->hdrs + r->hlen, sizeof r->hdrs - r->hlen, "%s: %s\r\n", name, val);
  if (n > 0 && r->hlen + n < sizeof r->hdrs) r->hlen += n;
}

// ---- requests ----
static ap_conn conn, other;

static ap_resp send_to(ap_conn *c, const char *method, const char *url, bool cseq, bool plist, const void *body, size_t n) {
  ap_req q = {.method = method, .url = url, .proto = "RTSP/1.0", .body = body, .body_len = n};
  if (cseq) { q.names[q.nhdr] = "CSeq"; q.vals[q.nhdr++] = "3"; }
  if (plist) { q.names[q.nhdr] = "Content-Type"; q.vals[q.nhdr++] = "application/x-apple-binary-plist"; }
  q.names[q.nhdr] = "User-Agent";
  q.vals[q.nhdr++] = "AirPlay/960.7.2";
  ap_resp r = {.code = 200, .reason = "OK"};
  ap_handle(c, &q, &r);
  return r;
}

static uint32_t fnv(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  while (n--) h = (h ^ *p++) * 16777619u;
  return h;
}

// GET /info {"qualifier": [what]}
static ap_resp info_qualified(const char *what) {
  bp_writer w;
  bp_writer_init(&w);
  int root = bp_w_dict(&w), q = bp_w_array(&w);
  bp_w_append(&w, q, bp_w_string(&w, what));
  bp_w_set(&w, root, "qualifier", q);
  size_t n;
  uint8_t *b = bp_w_finish(&w, &n);
  bp_writer_free(&w);
  ap_resp r = send_to(&conn, "GET", "/info", true, true, b, n);
  free(b);
  return r;
}

static bool has(const ap_resp *r, const char *key) {
  bp_reader p;
  return bp_dict_get(&p, bp_open(&p, r->body, r->body_len), key) >= 0;
}

static void test_info(void) {
  uint8_t mac[6] = {0x7C, 0x3E, 0x01, 0x02, 0xAB, 0xCD};
  memcpy(ap_cfg.hwaddr, mac, 6);
  ap_cfg.name = "ESP32 Agent";
  ap_cfg.width = 480, ap_cfg.height = 1040, ap_cfg.max_fps = 30;
  for (int i = 0; i < 32; i++) ap_pk[i] = (uint8_t)i;

  // Audio on: byte for byte what fleet link v13 (c4e7ceb) answered: the length and hash of its bodies, taken by
  // running these same requests through its handlers.c and mdns.c.
  static const struct { const char *what; size_t len; uint32_t hash; } V13[] = {
    {"full", 1107, 0x9a8c24fb}, {"ble", 880, 0xc7580c61}, {"txtAirPlay", 275, 0xfa4f5764}, {"txtRAOP", 295, 0xdbde2d08}};
  for (int off = 0; off < 2; off++) {
    ap_cfg.no_audio = off;
    ap_resp r[4] = {send_to(&conn, "GET", "/info", true, false, NULL, 0),
                    send_to(&conn, "GET", "/info?txtAirPlay&txtRAOP", false, false, NULL, 0), info_qualified("txtAirPlay"),
                    info_qualified("txtRAOP")};
    for (int i = 0; i < 4; i++) {
      CHECK(r[i].code == 200 && r[i].body);
      bool same = r[i].body_len == V13[i].len && fnv(r[i].body, r[i].body_len) == V13[i].hash;
      if (getenv("SHOW")) printf("%s: {\"%s\", %zu, 0x%08x}\n", off ? "off" : "on", V13[i].what, r[i].body_len, (unsigned)fnv(r[i].body, r[i].body_len));
      CHECK(same == !off);
    }
    bp_reader p;
    uint64_t features = 0;
    CHECK(bp_get_uint(&p, bp_dict_get(&p, bp_open(&p, r[0].body, r[0].body_len), "features"), &features));
    CHECK(features == (off ? 0x1A43F0E6u : 0x5A7FFEE6u));
    CHECK(has(&r[0], "initialVolume") == !off && has(&r[0], "audioLatencies") == !off && has(&r[0], "audioFormats") == !off);
    CHECK(has(&r[0], "displays") && has(&r[0], "deviceID") && has(&r[0], "pk"));
    CHECK(has(&r[1], "txtAirPlay") && has(&r[1], "txtRAOP") == !off);
    CHECK(has(&r[2], "txtAirPlay") && has(&r[3], "txtRAOP") == !off);
    // the TXT record in /info says the same features as /info itself
    const uint8_t *txt;
    size_t n;
    CHECK(bp_get_data(&p, bp_dict_get(&p, bp_open(&p, r[2].body, r[2].body_len), "txtAirPlay"), &txt, &n));
    char want[40];
    snprintf(want, sizeof want, "features=0x%X,0x0", (unsigned)features);
    bool found = false;
    for (size_t o = 0; o < n; o += 1 + txt[o]) found |= txt[o] == strlen(want) && !memcmp(txt + o + 1, want, txt[o]);
    CHECK(found);
    for (int i = 0; i < 4; i++) free(r[i].body);
  }
  ap_cfg.no_audio = false;
}

// ---- a session's log lines ----
static bool said(const char *line) {  // a whole line of the log
  size_t n = strlen(line);
  for (const char *p = logged; (p = strstr(p, line)); p++) if ((p == logged || p[-1] == '\n') && p[n] == '\n') return true;
  return false;
}

static void setup_session(ap_conn *c, bool details) {
  uint8_t zero[72] = {0};
  bp_writer w;
  bp_writer_init(&w);
  int root = bp_w_dict(&w);
  bp_w_set(&w, root, "ekey", bp_w_data(&w, zero, 72));
  bp_w_set(&w, root, "eiv", bp_w_data(&w, zero, 16));
  bp_w_set(&w, root, "timingPort", bp_w_uint(&w, 51125));
  bp_w_set(&w, root, "name", bp_w_string(&w, "Somebody's iPhone"));
  bp_w_set(&w, root, "model", bp_w_string(&w, "iPhone16,1"));
  if (details) {
    bp_w_set(&w, root, "sourceVersion", bp_w_string(&w, "960.7.2"));
    bp_w_set(&w, root, "osVersion", bp_w_string(&w, "27.0\n and a good deal more than fits"));
  }
  size_t n;
  uint8_t *b = bp_w_finish(&w, &n);
  bp_writer_free(&w);
  c->have_keymsg = true;
  ap_resp r = send_to(c, "SETUP", "rtsp://x/1", true, true, b, n);
  free(b);
  free(r.body);
}

// SETUP or TEARDOWN of the streams of these types (0: none); details: what iOS says of an audio stream.
static bool streams(ap_conn *c, const char *method, int t1, int t2, bool details) {
  bp_writer w;
  bp_writer_init(&w);
  int root = bp_w_dict(&w);
  if (t1) {
    int list = bp_w_array(&w), types[2] = {t1, t2};
    bp_w_set(&w, root, "streams", list);
    for (int i = 0; i < 2 && types[i]; i++) {
      int s = bp_w_dict(&w);
      bp_w_append(&w, list, s);
      bp_w_set(&w, s, "type", bp_w_uint(&w, types[i]));
      bp_w_set(&w, s, "ct", bp_w_uint(&w, details ? 2 : 8));
      bp_w_set(&w, s, "spf", bp_w_uint(&w, 480));
      bp_w_set(&w, s, "sr", bp_w_uint(&w, 44100));
      if (!details) continue;
      bp_w_set(&w, s, "audioFormat", bp_w_uint(&w, UINT64_MAX));
      bp_w_set(&w, s, "usingScreen", bp_w_bool(&w, true));
      bp_w_set(&w, s, "isMedia", bp_w_uint(&w, 1));
    }
  }
  size_t n;
  uint8_t *b = bp_w_finish(&w, &n);
  bp_writer_free(&w);
  ap_resp r = send_to(c, method, "rtsp://x/1", true, true, b, n);
  free(b);
  bool ports = r.body && has(&r, "streams") && r.code == 200 && !r.close;
  free(r.body);
  return ports;
}

static void test_session_lines(void) {
  logged[0] = 0;
  clock_ms = 10000, frames = 500;
  setup_session(&conn, true);
  CHECK(said("setup: sender AirPlay/960.7.2, sourceVersion 960.7.2, osVersion 27.0andagooddealmoretha"));
  CHECK(said("setup: session from iPhone16,1, timing port 51125"));
  streams(&conn, "SETUP", 110, 0, false);
  CHECK(said("setup: mirror stream on port 7100, type 110") && ap_mirror_owner == &conn);
  streams(&conn, "SETUP", 96, 0, false);
  CHECK(said("setup: audio stream ct=8 spf=480 sr=44100 type=96"));
  clock_ms += 254900, frames += 5120;
  streams(&conn, "TEARDOWN", 96, 0, false);
  CHECK(said("teardown (audio) after 254 s, 5120 video frames, audio was set up"));
  CHECK(!strstr(logged, "session: ended"));  // mirroring goes on without its sound
  clock_ms += 1000, frames += 3;
  streams(&conn, "TEARDOWN", 0, 0, false);
  CHECK(said("teardown (session) after 255 s, 5123 video frames, audio was set up"));
  CHECK(said("session: ended (teardown) after 255 s, 5123 video frames, audio was set up"));
  logged[0] = 0;
  ap_session_end(&conn, "connection closed");  // as rtsp.c after it: one summary only
  CHECK(!logged[0]);

  // Nothing extra said by the sender, no sound, and the connection just goes.
  setup_session(&conn, false);
  CHECK(said("setup: sender AirPlay/960.7.2, sourceVersion -, osVersion -"));
  streams(&conn, "SETUP", 110, 0, false);
  ap_session_end(&conn, "connection closed");
  CHECK(said("session: ended (connection closed) after 0 s, 0 video frames, audio never set up"));

  // Another phone's session takes the mirror stream.
  logged[0] = 0;
  setup_session(&conn, false);
  streams(&conn, "SETUP", 110, 0, false);
  setup_session(&other, false);
  streams(&other, "SETUP", 110, 0, false);
  CHECK(said("session: ended (another session took over) after 0 s, 0 video frames, audio never set up"));
  streams(&other, "TEARDOWN", 110, 96, false);
  CHECK(said("teardown (video, audio) after 0 s, 0 video frames, audio never set up") && !ap_mirror_owner);
  streams(&other, "TEARDOWN", 130, 0, false);
  CHECK(said("teardown (type 130), no session"));

  // With audio off, an audio stream that comes anyway is answered as ever, and said.
  logged[0] = 0;
  ap_cfg.no_audio = true;
  setup_session(&conn, true);
  CHECK(streams(&conn, "SETUP", 96, 0, true) && audio_ct == 2);
  CHECK(said("setup: an audio stream although apaudio is off"));
  CHECK(strstr(logged, "sr=44100 type=96 audioFormat=18446744073709551615 usingScreen=1 isMedia=1 (not AAC-ELD"));
  ap_cfg.no_audio = false;

  CHECK(!strstr(logged, "Somebody"));  // the phone's name stays out of the log
  CHECK(longest < 160);                // rtsp.c cuts there
}

int main(void) {
  test_info();
  test_session_lines();
  if (fails) { printf("%d airplay checks failed\n", fails); return 1; }
  puts("airplay: all tests passed");
  return 0;
}
