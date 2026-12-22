// Fleet link (fleet_link.h, docs/fleet-server.md): HTTPS to the dashboard server, the app's `ui`/`picks` lines in,
// `btn` lines out. The state machine is src/fleet/fleet.c (host tested); this file is the Wi-Fi and the task.
#include "fleet_link.h"
#include "board_support.h"

#ifdef HID_DUAL
#include <new>
#include <stdarg.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <freertos/semphr.h>
#include <freertos/idf_additions.h>
#include <esp_heap_caps.h>
#include "mbedtls/platform.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include "ble_link.h"
#include "hid_mode.h"
#include "netcfg.h"
#include "radio_cfg.h"
#include "logbuf.h"
#include "version.h"
#include "video_link.h"
#include "src/airplay/airplay.h"
#include "ota.h"
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#include "src/fleet/fleet.h"

#define FLEET_LINK_VERSION "14"
// hid_bridge.ino: the board's own command handler (the app's, the CLI's and USB serial's lines) and its status.
String board(const String &line, const String &id, char who);
String statusJson(bool full, char who);
size_t boardHealthJson(char *out, size_t n);  // the heartbeat's "health", without the link's own note
static const uint32_t POLL_MS = 3000;          // ask for a command this often while ready
static const uint32_t BEAT_IDLE_MS = 15000;    // heartbeat while nothing runs
static const uint32_t BEAT_BUSY_MS = 5000;     // ... and while a command runs (the server may cancel it)
static const uint32_t RETRY_MIN_MS = 2000, RETRY_MAX_MS = 60000;  // after a network error, doubling
static const uint32_t CONNECT_MS = 10000;  // a new connection: TCP and the TLS handshake
// The answer to a small request (heartbeat, ack, an empty live batch). A stale kept-alive connection hangs
// until this runs out and then gets one more try on a new connection (exchange()), so it costs this, not 10 s.
static const uint32_t SMALL_TIMEOUT_MS = 6000;
// The command poll's answer. Longer than SMALL_TIMEOUT_MS: a poll the server answers slower than 6 s has already
// claimed its command, and a retry would leave that command claimed but never run.
static const uint32_t POLL_TIMEOUT_MS = 10000;
static const uint32_t LIVE_TIMEOUT_MS = 20000;  // a live batch of up to LIVE_CAP, and the server's answer after it
static const size_t RESULT_CAP = 4096, STATE_CAP = 4096, BODY_CAP = 8192;  // all in PSRAM
// The heartbeat's "health": the board's numbers (~260 bytes) and the link's last note as a JSON string (at most
// 6 bytes for each of its 199). The body has room: 8 KB for the 4 KB state, this and ~300 bytes of its own.
static const size_t HEALTH_CAP = 320 + 6 * 200;
// The live feed: a batch of at most LIVE_CAP bytes of video, sent this often while someone watches; the server's
// `live` keeps it on for LIVE_HOLD_MS (it says so in every poll and live answer while the device page shows the
// feed). A batch is read out of the stored video as it is sent: no buffer for it (video_link.h).
static const size_t LIVE_CAP = 256 * 1024;
static const uint32_t LIVE_MS = 250, LIVE_IDLE_MS = 2000, LIVE_HOLD_MS = 10000;

static fleet *core;                // in PSRAM: internal RAM is short on the USB+BLE image
static SemaphoreHandle_t mu;
static TaskHandle_t task;
static String cfgUrl, cfgKey;      // NVS "fleet"; changed by `fleet` in loop(), read by the task under mu
static String boardName;
static volatile bool beatSoon;
static uint32_t restartAt;  // `fleet {... "name"}`: restart once the reply is out, to advertise the new name
static volatile bool reached;  // a heartbeat got through since boot (fleet_reached)
static char build[17];         // the running image's ELF SHA-256 (heartbeat "build"): 8 hex digits, all ESP-IDF keeps
static char lastNote[200] = "not started";  // what the link did last, for `fleet` (no secrets)

struct Lock {
  Lock() { xSemaphoreTake(mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mu); }
};

static bool configured() {
  Lock l;
  return cfgUrl.length() && cfgKey.length();
}

bool fleet_active() { return core && hid_ble() && configured(); }
bool fleet_reached() { return reached; }
bool board_fleet_identity() { return fleet_active(); }

static void note(const char *fmt, ...) {
  char b[sizeof lastNote];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (strcmp(b, lastNote)) {
    memcpy(lastNote, b, sizeof b);
    board_log("fleet: %s", b);
  }
}

// mbedTLS allocates its TLS buffers (~40 KB a session) in internal RAM (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC in this
// core: esp_mbedtls_mem_calloc is heap_caps_calloc(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)), which this image does not
// have to spare. The fleet task's allocations go to PSRAM instead; everyone else's (AirPlay, the CLI link) stay
// where they were. heap_caps_free frees either.
static void *fleetCalloc(size_t n, size_t size) {
  if (task && xTaskGetCurrentTaskHandle() == task) {
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
  }
  return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void fleetFree(void *p) { heap_caps_free(p); }

// ---- HTTP ----

struct Http {
  NetworkClientSecure tls;
  NetworkClient plain;
  HTTPClient http;
};

static void closeConnection(Http &h) {
  h.http.end();
  h.tls.stop();
  h.plain.stop();
}

// What a request on a connection that went stale while it sat kept-alive ends with: the server (or something on the
// way) dropped it unseen, so the request goes nowhere and its answer never comes. A failed connect is not one of
// these: it was a new connection already.
static bool staleConnection(int code) {
  // SEND_HEADER_FAILED: on a connection the peer reset, the header write fails first and no request reached the server.
  return code == HTTPC_ERROR_READ_TIMEOUT || code == HTTPC_ERROR_CONNECTION_LOST ||
         code == HTTPC_ERROR_SEND_PAYLOAD_FAILED || code == HTTPC_ERROR_NOT_CONNECTED ||
         code == HTTPC_ERROR_SEND_HEADER_FAILED;
}

// One request on the kept-alive connection: send() adds its headers and sends it. A dropped connection shows only when
// the next request on it hangs (link v11: 49 of 112 timeouts came 10 s after a good request on the same
// connection), so a request that failed that way on a reused connection goes once more, on a new one. Only for
// requests the server may see twice: the heartbeat, the poll, a live batch (the server skips frames it has) and an
// ack (the server takes a repeated ack as the same one). Never a snap: MBs to send again. rewind() puts a streamed
// body back to its start for the second try.
template <typename Send, typename Rewind>
static int exchange(Http &h, const String &url, uint32_t timeoutMs, String &resp, Send send, Rewind rewind) {
  NetworkClient &client = url.startsWith("https://") ? static_cast<NetworkClient &>(h.tls) : h.plain;
  for (int attempt = 0;; attempt++) {
    bool reused = client.available() > 0 || client.connected();  // what HTTPClient checks before it reuses one
    h.http.setReuse(true);  // one TLS handshake, then requests on the same connection
    h.http.setConnectTimeout(CONNECT_MS);
    h.http.setTimeout(timeoutMs);
    if (!h.http.begin(client, url)) return -1;
    int code = send();
    resp = code > 0 ? h.http.getString() : String();
    h.http.end();
    if (attempt || !reused || !staleConnection(code)) return code;
    // In the log, not `fleet`'s note: how often it happens is the point (a success after it leaves no other trace).
    board_log("fleet: %s on a kept-alive connection, sending again on a new one", HTTPClient::errorToString(code).c_str());
    closeConnection(h);
    rewind();
  }
}

static int request(Http &h, const String &base, const String &key, bool post, const String &path, const char *body,
                   String &resp, uint32_t timeoutMs = SMALL_TIMEOUT_MS) {
  return exchange(
      h, base + path, timeoutMs, resp,
      [&] {
        h.http.addHeader("X-Device-Key", key);
        if (!post) return h.http.GET();
        h.http.addHeader("Content-Type", "application/json");
        return h.http.POST((uint8_t *)body, strlen(body));
      },
      [] {});
}

// `snap`: the stored video (video_link.h) as the body, pulled a piece at a time while HTTPClient sends it.
class SnapBody : public Stream {
 public:
  explicit SnapBody(VideoUpload &u) : u(u) {}
  int available() override { return (int)(u.size - u.done); }
  size_t readBytes(char *b, size_t n) override { return video_upload_read(u, (uint8_t *)b, n); }
  int read() override {
    uint8_t c;
    return video_upload_read(u, &c, 1) ? c : -1;
  }
  int peek() override { return -1; }
  size_t write(uint8_t) override { return 0; }

 private:
  VideoUpload &u;
};

static int uploadSnap(Http &h, const String &base, const String &key, const char *id, VideoUpload &u, String &resp) {
  bool secure = base.startsWith("https://");
  NetworkClient &client = secure ? static_cast<NetworkClient &>(h.tls) : h.plain;
  h.http.setReuse(true);
  h.http.setConnectTimeout(10000);
  h.http.setTimeout(30000);  // MBs over the board's Wi-Fi, and the server's answer after them
  if (!h.http.begin(client, base + "/api/v1/esp32/fleet/commands/" + id + "/snap")) return -1;
  h.http.addHeader("X-Device-Key", key);
  h.http.addHeader("Content-Type", "video/h264");
  SnapBody body(u);
  int code = h.http.sendRequest("POST", &body, u.size);
  resp = code > 0 ? h.http.getString() : String();
  h.http.end();
  h.http.setTimeout(10000);
  return code;
}

static String failure(Http &h, const String &base, int code);

// `ota {image_id, size, sha256}`: downloads the image from the dashboard into the other app slot (ota.h's writer
// does the flash writes), checked against the SHA-256 the command names. "" when it is in and boots next.
static String installImage(Http &h, const String &base, const String &key, const cJSON *payload) {
  const cJSON *jid = cJSON_GetObjectItemCaseSensitive(payload, "image_id");
  const cJSON *jsize = cJSON_GetObjectItemCaseSensitive(payload, "size");
  const cJSON *jsha = cJSON_GetObjectItemCaseSensitive(payload, "sha256");
  if (!cJSON_IsNumber(jid) || !cJSON_IsNumber(jsize) || !cJSON_IsString(jsha) || strlen(jsha->valuestring) != 64)
    return "usage: ota {\"image_id\":N,\"size\":N,\"sha256\":\"<64 hex>\"}";
  size_t size = (size_t)jsize->valuedouble;
  const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
  if (!slot) return "no update slot on this board";
  if (size < 1024 || size > slot->size) return "image size " + String((unsigned)size) + " does not fit the slot";
  String err;
  OtaWriter *w = ota_writer_start(size, err);
  if (!w) return err;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  size_t got = 0;
  bool secure = base.startsWith("https://");
  NetworkClient &client = secure ? static_cast<NetworkClient &>(h.tls) : h.plain;
  h.http.setReuse(false);  // the connection ends with the reboot anyway
  h.http.setTimeout(20000);
  int code = -1;
  if (buf && h.http.begin(client, base + "/api/v1/esp32/firmware/" + String((long)jid->valuedouble) + ".bin")) {
    h.http.addHeader("X-Device-Key", key);
    code = h.http.GET();
    if (code == 200) {
      NetworkClient *in = h.http.getStreamPtr();
      uint32_t last = millis();
      while (got < size && (int32_t)(millis() - last) < 20000) {
        int avail = in->available();
        if (avail <= 0) {
          if (!in->connected()) break;
          delay(5);
          continue;
        }
        size_t n = in->readBytes(buf, min((size_t)avail, min((size_t)2048, size - got)));
        if (!n) continue;
        mbedtls_sha256_update(&sha, buf, n);
        if (!ota_writer_put(w, buf, n)) break;
        got += n;
        last = millis();
      }
    }
    h.http.end();
  }
  h.http.setReuse(true);
  h.http.setTimeout(10000);
  uint8_t d[32];
  char hex[65];
  mbedtls_sha256_finish(&sha, d);
  mbedtls_sha256_free(&sha);
  for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", d[i]);
  bool complete = got == size, matches = complete && !strcasecmp(hex, jsha->valuestring);
  String werr;
  bool in = ota_writer_finish(w, matches, werr);
  if (buf) heap_caps_free(buf);
  if (in) return "";
  if (werr.length() && werr != "the download stopped") return werr;  // the writer's own reason (wrong board image, ...)
  if (code != 200) return "download failed: " + (code > 0 ? "HTTP " + String(code) : failure(h, base, code));
  if (!complete) return "download stopped at " + String((unsigned)got) + " of " + String((unsigned)size) + " bytes";
  if (!matches) return "the image does not match its sha256";
  return werr.length() ? werr : String("not installed");
}

class LiveBody : public Stream {
 public:
  explicit LiveBody(VideoLive &l, size_t size) : l(l), left(size) {}
  int available() override { return (int)left; }
  size_t readBytes(char *b, size_t n) override {
    if (n > left) n = left;
    size_t got = video_live_read(l, (uint8_t *)b, n);
    left -= got;
    return got;
  }
  int read() override {
    uint8_t c;
    return readBytes((char *)&c, 1) ? c : -1;
  }
  int peek() override { return -1; }
  size_t write(uint8_t) override { return 0; }

 private:
  VideoLive &l;
  size_t left;
};

// The live feed's planned batch (video_link.h frames), n bytes, or none with why. Its answer says whether to go on
// (`live`) and whether to start over from the GOP (`restart`: the server lost the stream's start).
static int postLive(Http &h, const String &base, const String &key, VideoLive &l, size_t n, const String &why,
                    String &resp) {
  int item = l.item;  // where the planned batch's bytes start: a second try sends them again from here
  size_t pos = l.pos;
  return exchange(
      h, base + "/api/v1/esp32/fleet/live", n ? LIVE_TIMEOUT_MS : SMALL_TIMEOUT_MS, resp,
      [&] {
        h.http.addHeader("X-Device-Key", key);
        h.http.addHeader("Content-Type", "application/octet-stream");
        if (l.start) h.http.addHeader("X-Live-Start", "1");
        if (why.length()) h.http.addHeader("X-Live-Why", why);
        if (!n) return h.http.POST((uint8_t *)"", 0);
        LiveBody body(l, n);
        return h.http.sendRequest("POST", &body, n);
      },
      [&] {
        l.item = item;
        l.pos = pos;
      });
}

// Why a request failed, for `fleet` and the log: the HTTP status, or the error with whether the name resolved and,
// for a failed connect (HTTPClient says "connection refused" for every one), the TLS library's own error. Only then:
// the TLS client keeps its last error from whatever handshake set it, so after a read timeout on an open connection
// it told of an old one ("entropy source failed" on plain timeouts, link v11).
static String failure(Http &h, const String &base, int code) {
  if (code == 401) return "HTTP 401 (wrong device key?)";
  if (code >= 0) return "HTTP " + String(code);
  String out = HTTPClient::errorToString(code);
  if (code == HTTPC_ERROR_CONNECTION_REFUSED && base.startsWith("https://")) {
    char e[96] = "";
    int tlsErr = h.tls.lastError(e, sizeof e);
    if (tlsErr) out += " (TLS -0x" + String(-tlsErr, HEX) + ": " + e + ")";
  }
  int start = base.indexOf("://") + 3;
  int end = base.indexOf('/', start);
  String host = base.substring(start, end < 0 ? base.length() : end);
  int colon = host.indexOf(':');
  if (colon >= 0) host = host.substring(0, colon);
  IPAddress ip;
  out += Network.hostByName(host.c_str(), ip) ? ", dns " + ip.toString() : String(", dns failed");
  out += ", heap " + String((unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return out;
}

// Acks waiting to go out: a final one must not be lost to a network blip; a newer "running" one replaces the last.
struct Ack {
  char id[FLEET_ID_MAX + 1];
  char status[16];
  char *result;  // RESULT_CAP, PSRAM
};
static Ack acks[4];
static int ackCount;  // the task's; loop() only looks at it (fleet_console_told)

static void queueAck(const char *id, const char *status, const char *result) {
  if (ackCount && !strcmp(acks[ackCount - 1].id, id) && !strcmp(acks[ackCount - 1].status, "running")) ackCount--;
  if (ackCount == 4) {  // never in practice: one command at a time. Keep the newest.
    char *r = acks[0].result;
    memmove(acks, acks + 1, 3 * sizeof *acks);
    acks[3].result = r;
    ackCount--;
  }
  Ack &a = acks[ackCount++];
  snprintf(a.id, sizeof a.id, "%s", id);
  snprintf(a.status, sizeof a.status, "%s", status);
  snprintf(a.result, RESULT_CAP, "%s", result);
}

static void dropAck() {
  char *r = acks[0].result;
  memmove(acks, acks + 1, (ackCount - 1) * sizeof *acks);
  acks[--ackCount].result = r;
}

// Screen Mirroring as the heartbeat's `mirror` says it: off, connected (the iPhone picked the board, no video yet) or on.
static const char *mirrorState() {
  int ap = airplay_state();
  return ap == AIRPLAY_STREAMING ? "on" : ap == AIRPLAY_CONNECTED ? "connected" : "off";
}

// The heartbeat's body: who the board is, its health (nullptr: left out), the fleet state. Returns the length it
// needs; BODY_CAP or more: it was cut and is not JSON.
static size_t beatBody(char *body, const char *state, const char *health) {
  size_t o = snprintf(body, BODY_CAP, "{\"status\":\"online\",\"display_name\":");
  o += fleet_json_str(body + o, BODY_CAP - o, boardName.c_str());
  // Screen Mirroring: off, connected (the iPhone picked the board, no video yet) or on; and ms since the last
  // frame (a still screen sends a few a second). The dashboard restarts mirroring from it (device page).
  const char *mirror = mirrorState();
  if (o < BODY_CAP)
    o += snprintf(body + o, BODY_CAP - o,
                  ",\"model\":\"ESP32-S3\",\"fw\":\"%s\",\"build\":\"%s\",\"fleet_link\":\"%s\",\"transport\":\"wifi\","
                  "\"ip\":\"%s\",\"mirror\":\"%s\",\"vage\":%lu,\"up\":%lu",
                  FW_VERSION, build, FLEET_LINK_VERSION, net_ip().c_str(), mirror,
                  (unsigned long)video_stats(FROM_APP).age_ms, (unsigned long)(millis() / 1000));
  if (health && o < BODY_CAP) o += snprintf(body + o, BODY_CAP - o, ",\"health\":%s", health);
  if (o < BODY_CAP) o += snprintf(body + o, BODY_CAP - o, ",\"fleet\":%s}", state);
  return o;
}

// The board's health for the heartbeat: hid_bridge.ino's numbers, then what the link did last ("note"). False: it
// did not fit (never with HEALTH_CAP) and the heartbeat goes without.
static bool healthJson(char *out) {
  size_t o = boardHealthJson(out, HEALTH_CAP);
  if (!o || o >= HEALTH_CAP) return false;
  o--;  // over the closing brace
  o += snprintf(out + o, HEALTH_CAP - o, ",\"note\":");
  if (o < HEALTH_CAP) o += fleet_json_str(out + o, HEALTH_CAP - o, lastNote);
  if (o < HEALTH_CAP) o += snprintf(out + o, HEALTH_CAP - o, "}");
  return o < HEALTH_CAP;
}

// ---- the task ----

static void fleetTask(void *) {
  Http *h = new (heap_caps_malloc(sizeof(Http), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) Http();
  h->tls.useBuiltinCACertBundle();  // the Mozilla roots built into the core
  char *state = (char *)heap_caps_malloc(STATE_CAP, MALLOC_CAP_SPIRAM);
  char *body = (char *)heap_caps_malloc(BODY_CAP, MALLOC_CAP_SPIRAM);
  char *result = (char *)heap_caps_malloc(RESULT_CAP, MALLOC_CAP_SPIRAM);
  char *health = (char *)heap_caps_malloc(HEALTH_CAP, MALLOC_CAP_SPIRAM);
  for (Ack &a : acks) a.result = (char *)heap_caps_malloc(RESULT_CAP, MALLOC_CAP_SPIRAM);
  uint32_t lastBeat = 0, lastPoll = 0, retryAt = 0, retryMs = RETRY_MIN_MS;
  VideoLive *live = (VideoLive *)heap_caps_calloc(1, sizeof(VideoLive), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!live) board_log("fleet: no memory for the live feed");
  bool liveActive = false;  // the feed is on (logged once each way)
  uint32_t liveUntil = 0, lastLive = 0;
  bool liveFull = false;  // the last batch was full: more is waiting (a catch-up), send again at once
  bool wasActive = false;
  const char *lastMirror = nullptr;  // the Screen Mirroring state last logged (nullptr: none yet)
  String resp;
  for (;;) {
    bool liveOn = liveUntil && (int32_t)(millis() - liveUntil) < 0;
    vTaskDelay(pdMS_TO_TICKS(liveOn ? (liveFull ? 1 : LIVE_MS) : 500));
    String url, key;
    {
      Lock l;
      url = cfgUrl;
      key = cfgKey;
    }
    if (!url.length() || !key.length() || !hid_ble()) {
      if (wasActive) { h->http.end(); h->tls.stop(); h->plain.stop(); wasActive = false; }
      note(url.length() ? "off: the board is in USB input mode (fleet needs Bluetooth input)" : "off: no server set");
      continue;
    }
    wasActive = true;
    // Every change of Screen Mirroring, in the log (the dashboard's link report reads stretches without video from
    // it) and in a heartbeat at once (the dashboard stops or starts asking for the live feed on it). Not note(): it
    // would push the link's own last note out of `fleet`.
    const char *mirror = mirrorState();
    if (!lastMirror || strcmp(mirror, lastMirror)) {
      lastMirror = mirror;
      board_log("fleet: mirror: %s", mirror);
      beatSoon = true;
    }
    if (strcmp(net_mode(), "sta") || !net_up()) {
      note("waiting for a home Wi-Fi with internet (the board's own hotspot has none)");
      continue;
    }
    uint32_t now = millis();
    if (retryAt && (int32_t)(now - retryAt) < 0) continue;

    // Reports from the state machine become acks.
    {
      Lock l;
      char st[16];
      while (fleet_take_report(core, now, st, sizeof st, result, RESULT_CAP)) queueAck(core->cmd_id, st, result);
    }
    bool failed = false;
    while (ackCount && !failed) {
      Ack &a = acks[0];
      size_t o = snprintf(body, BODY_CAP, "{\"status\":\"%s\",\"result\":%s", a.status, a.result);
      const char *err = strstr(a.result, "\"error\":");
      if (err && o < BODY_CAP) {  // the dashboard keeps error_message apart from the result
        cJSON *r = cJSON_Parse(a.result);
        const cJSON *e = r ? cJSON_GetObjectItemCaseSensitive(r, "error") : nullptr;
        if (cJSON_IsString(e)) {
          o += snprintf(body + o, BODY_CAP - o, ",\"error\":");
          o += fleet_json_str(o < BODY_CAP ? body + o : nullptr, o < BODY_CAP ? BODY_CAP - o : 0, e->valuestring);
        }
        cJSON_Delete(r);
      }
      if (o < BODY_CAP) o += snprintf(body + o, BODY_CAP - o, "}");
      if (o >= BODY_CAP)  // never with these sizes; still, a cut body is not JSON and the ack would be lost
        snprintf(body, BODY_CAP, "{\"status\":\"%s\",\"result\":{},\"error\":\"result too long for the board\"}", a.status);
      int code = request(*h, url, key, true, String("/api/v1/esp32/fleet/commands/") + a.id + "/ack", body, resp);
      if (code >= 200 && code < 300) {
        note("acked %s %s", a.id, a.status);
        dropAck();
      } else if (code == 404 || code == 422 || code == 400) {  // the server will never take it: don't block the queue
        note("ack for %s refused: HTTP %d", a.id, code);
        dropAck();
      } else {
        failed = true;
        note("ack failed: %s", failure(*h, url, code).c_str());
      }
    }

    bool busy, ready;
    const char *why;
    {
      Lock l;
      busy = fleet_busy(core);
      ready = fleet_ready(core, now, &why) && !ackCount;
    }
    // Not ready for intents (no app, a run going): still take console commands, so the board can be looked at
    // and driven from the dashboard when the app is not there.
    bool consoleOnly = !ready && !busy && !ackCount;
    if (!failed && (beatSoon || !lastBeat || now - lastBeat >= (busy ? BEAT_BUSY_MS : BEAT_IDLE_MS))) {
      {
        Lock l;
        if (fleet_state_json(core, now, state, STATE_CAP) >= STATE_CAP) snprintf(state, STATE_CAP, "{}");  // cut: not JSON
      }
      // A cut body is not JSON and the server would refuse it: the health goes first, then the state.
      if (beatBody(body, state, health && healthJson(health) ? health : nullptr) >= BODY_CAP &&
          beatBody(body, state, nullptr) >= BODY_CAP)
        beatBody(body, "{}", nullptr);
      int code = request(*h, url, key, true, "/api/v1/esp32/heartbeat", body, resp);
      if (code >= 200 && code < 300) {
        beatSoon = false;
        lastBeat = now;
        reached = true;
        cJSON *r = cJSON_Parse(resp.c_str());
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "cancel"))) {
          Lock l;
          fleet_cancel(core);
          note("the server cancelled the running command");
        }
        cJSON_Delete(r);
        note(ready ? "online, ready" : "online, not ready: %s", why);
      } else {
        failed = true;
        note("heartbeat failed: %s", failure(*h, url, code).c_str());
      }
    }

    // While an intent runs, only a `snap` (the screen, to watch the run) is taken.
    bool snapOnly = busy && !ackCount;
    if (!failed && (ready || consoleOnly || snapOnly) && now - lastPoll >= POLL_MS) {
      lastPoll = now;
      int code = request(*h, url, key, false,
                         ready         ? "/api/v1/esp32/fleet/commands?limit=1"
                         : consoleOnly ? "/api/v1/esp32/fleet/commands?limit=1&types=board,snap,ota"
                                       : "/api/v1/esp32/fleet/commands?limit=1&types=snap",
                         nullptr, resp, POLL_TIMEOUT_MS);
      if (code >= 200 && code < 300) {
        cJSON *r = cJSON_Parse(resp.c_str());
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "live"))) liveUntil = (millis() + LIVE_HOLD_MS) | 1;
        const cJSON *cmds = r ? cJSON_GetObjectItemCaseSensitive(r, "commands") : nullptr;
        const cJSON *first = cJSON_IsArray(cmds) ? cJSON_GetArrayItem(cmds, 0) : nullptr;
        char *one = first ? cJSON_PrintUnformatted(first) : nullptr;
        cJSON_Delete(r);
        fleet_cmd *c = one ? (fleet_cmd *)heap_caps_malloc(sizeof(fleet_cmd), MALLOC_CAP_SPIRAM) : nullptr;
        bool parsed = c && fleet_parse_command(one, c);
        if (parsed && c->kind == FLEET_CMD_SNAP) {
          // The server finishes the command from the upload (it decodes the picture); the board acks only a failure.
          String err;
          VideoUpload *u = (VideoUpload *)heap_caps_malloc(sizeof(VideoUpload), MALLOC_CAP_SPIRAM);
          if (!u) {
            err = "no memory";
          } else if (video_upload_begin(*u, err)) {
            uint32_t t0 = millis();
            int up = uploadSnap(*h, url, key, c->id, *u, resp);
            if (up >= 200 && up < 300) {
              note("snap %s: %u KB, %d AUs%s in %lu ms", c->id, (unsigned)(u->size / 1024), u->r.aus,
                   u->r.partial ? " (partial)" : "", (unsigned long)(millis() - t0));
            } else if (up == 404 || up == 409 || up == 400) {
              note("snap %s refused: HTTP %d", c->id, up);  // cancelled or not ours: nothing to ack
            } else {
              err = "upload failed: " + failure(*h, url, up);
              h->http.end();
              h->tls.stop();
              h->plain.stop();
            }
            video_upload_end(*u);
          }
          if (u) heap_caps_free(u);
          if (err.length()) {
            note("snap %s: %s", c->id, err.c_str());
            size_t o = snprintf(result, RESULT_CAP, "{\"error\":");
            o += fleet_json_str(result + o, RESULT_CAP - o, err.c_str());
            snprintf(result + o, RESULT_CAP > o ? RESULT_CAP - o : 0, "}");
            queueAck(c->id, "failed", result);
          }
          beatSoon = true;
        } else if (parsed && c->kind == FLEET_CMD_OTA) {
          // Taken only while nothing runs (the poll asks for it then). In: ack, then boot the new image; it keeps
          // itself only once it reaches the dashboard (hid_bridge.ino), so a bad one goes back to this one.
          cJSON *whole = cJSON_Parse(one);
          const cJSON *p = whole ? cJSON_GetObjectItemCaseSensitive(whole, "payload") : nullptr;
          note("command %s (ota): downloading", c->id);
          uint32_t t0 = millis();
          String err = installImage(*h, url, key, p);
          cJSON_Delete(whole);
          if (err.length()) {
            note("ota %s: %s", c->id, err.c_str());
            size_t o = snprintf(result, RESULT_CAP, "{\"error\":");
            o += fleet_json_str(result + o, RESULT_CAP - o, err.c_str());
            snprintf(result + o, RESULT_CAP > o ? RESULT_CAP - o : 0, ",\"build\":\"%s\"}", build);
            queueAck(c->id, "failed", result);
          } else {
            snprintf(result, RESULT_CAP, "{\"rebooting\":true,\"from_build\":\"%s\",\"seconds\":%lu}", build,
                     (unsigned long)((millis() - t0) / 1000));
            snprintf(body, BODY_CAP, "{\"status\":\"running\",\"result\":%s}", result);
            // running, not success: the dashboard marks it done when the new build says hello
            int code = request(*h, url, key, true, String("/api/v1/esp32/fleet/commands/") + c->id + "/ack", body, resp);
            note("ota %s: in, rebooting (ack HTTP %d)", c->id, code);
            delay(500);
            ESP.restart();
          }
          beatSoon = true;
        } else if (parsed) {
          char err[FLEET_ERR_MAX + 1];
          bool ok;
          {
            Lock l;
            ok = fleet_start(core, c, millis(), err, sizeof err);
          }
          note("command %s (%s): %s", c->id, c->type, ok ? "started" : err);
          if (!ok) {
            size_t o = snprintf(result, RESULT_CAP, "{\"error\":");
            o += fleet_json_str(result + o, RESULT_CAP - o, err);
            snprintf(result + o, RESULT_CAP > o ? RESULT_CAP - o : 0, "}");
            queueAck(c->id, "failed", result);
          }
          beatSoon = true;
        }
        if (c) heap_caps_free(c);
        if (one) cJSON_free(one);
      } else {
        failed = true;
        note("poll failed: %s", failure(*h, url, code).c_str());
      }
    }

    // The live feed: while the dashboard says someone watches, send what the video got since the last batch.
    liveOn = liveUntil && (int32_t)(millis() - liveUntil) < 0;
    liveFull = false;
    if (!failed && liveOn && live) {
      if (!liveActive) {
        // The feed goes on from where it was. It used to start over from the GOP here, but once the stored video is
        // full there is no decodable start to go back to: a pause of the feed (uploads failing for a while on a weak
        // link) then lost the server's place for good. A server that has no start asks for one (`restart`).
        liveActive = true;
        note("live: on (PSRAM free %u KB, internal %u KB)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
      }
      {
        String why;
        gop_read before = live->r;  // where this batch starts: a failed upload goes back to it
        bool begunBefore = live->begun;
        size_t n = video_live_plan(*live, LIVE_CAP, why);
        if (n || millis() - lastLive >= LIVE_IDLE_MS) {
          if (!n && why.length()) note("live: %s", why.c_str());
          int code = postLive(*h, url, key, *live, n, why, resp);
          if (code >= 200 && code < 300) {
            lastLive = millis();
            liveFull = n > LIVE_CAP / 2;
            cJSON *r = cJSON_Parse(resp.c_str());
            liveUntil = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "live")) ? (millis() + LIVE_HOLD_MS) | 1 : 0;
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "restart"))) live->begun = false;
            cJSON_Delete(r);
          } else {
            failed = true;
            // The server may not have this batch: plan it again from the same place (it skips frames it already
            // has, by their timestamps). Starting over from the GOP instead lost the stream once that was full.
            live->r = before;
            live->begun = begunBefore;
            note("live failed: %s", failure(*h, url, code).c_str());
          }
        }
      }
    } else if (liveActive && !liveOn) {
      liveActive = false;
      liveUntil = 0;
      note("live: off");
    }

    if (failed) {  // back off; the connection is reopened on the next request
      h->http.end();
      h->tls.stop();
      h->plain.stop();
      retryAt = (millis() + retryMs) | 1;
      retryMs = retryMs * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retryMs * 2;
    } else {
      retryAt = 0;
      retryMs = RETRY_MIN_MS;
    }
  }
}

// ---- the board's side ----

void fleet_begin(const String &name) {
  boardName = name;
  mu = xSemaphoreCreateMutex();
  core = (fleet *)heap_caps_calloc(1, sizeof(fleet), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!mu || !core) {
    board_log("fleet: no memory, off");
    core = nullptr;
    return;
  }
  fleet_init(core);
  Preferences p;
  if (p.begin("fleet", true)) {  // NVS from setup(): the task's stack is in PSRAM and must not touch flash
    if (p.isKey("url")) cfgUrl = p.getString("url");
    if (p.isKey("key")) cfgKey = p.getString("key");
    p.end();
  }
  esp_app_get_elf_sha256(build, sizeof build);
  radio_ble_dbm();  // the radio settings come out of NVS on their first read: here, not in the task (its health)
#ifdef BUILD_TAG  // flash.sh --tag N: the same firmware as a distinct image, to test an update from the dashboard
  board_log("fleet: build tag %d", BUILD_TAG);
#endif
  mbedtls_platform_set_calloc_free(fleetCalloc, fleetFree);
  // Core 0 at the lowest priority: under AirPlay (5-6), away from loop()'s HID commands on core 1.
  if (xTaskCreatePinnedToCoreWithCaps(fleetTask, "fleet", 12 * 1024, nullptr, 1, &task, 0,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    board_log("fleet: task failed to start");
    task = nullptr;
  }
  board_log("fleet: %s", cfgUrl.length() ? "server set" : "no server set (`fleet {\"url\":...,\"key\":...}`)");
}

void fleet_poll(bool app, bool hid) {
  if (restartAt && (int32_t)(millis() - restartAt) >= 0) ESP.restart();  // a new name (fleet_command)
  if (!core) return;
  char line[32];
  bool say;
  {
    Lock l;
    fleet_link(core, app, hid, millis());
    say = fleet_tick(core, millis(), line, sizeof line);
    if (core->report) beatSoon = true;
  }
  if (say && app) {
    board_log("fleet: to the app: %s", line);
    ble_reply(line);  // unprompted, like the StopWatch's buttons
  }
  // The dashboard's console: one line at a time, run here in loop() like any other command line, the lock not held
  // (a `type` takes a while, and `fleet` takes the lock itself).
  char consoleLine[FLEET_LINE_MAX + 1];
  bool run;
  {
    Lock l;
    run = fleet_console_next(core, millis(), consoleLine, sizeof consoleLine);
  }
  if (run) {
    String cmd(consoleLine), reply;
    if (cmd == "status") reply = "ok " + statusJson(true, FROM_APP);
    else reply = board(cmd, "0", FROM_APP);
    if (!reply.length()) reply = "ok";  // a command that answers later over Bluetooth (none allowed here today)
    board_log("fleet: console: %s -> %.60s", consoleLine, reply.c_str());
    Lock l;
    fleet_console_reply(core, reply.c_str(), millis());
  }
}

bool fleet_app_line(const String &cmd, const String &arg, String &reply) {
  if (!fleet_active()) return false;
  Lock l;
  uint32_t now = millis();
  if (cmd == "ui") reply = fleet_ui_line(core, arg.c_str(), now) ? "ok" : "err usage: ui {json} | ui off";
  else if (cmd == "picks") reply = fleet_picks_line(core, arg.c_str()) >= 0 ? "ok" : "err usage: picks [\"name\", ...]";
  else if (cmd == "answer" || cmd == "answer+") { fleet_answer_line(core, arg.c_str(), cmd == "answer+"); reply = "ok"; }
  else if (cmd == "voice") reply = "ok";  // no microphone here: nothing to show
  else return false;
  return true;
}

void fleet_app_log(const char *line) {
  if (!fleet_active()) return;
  Lock l;
  fleet_log_line(core, line);
}

bool fleet_run_going() {
  if (!fleet_active()) return false;
  Lock l;
  return fleet_running(core);
}

bool fleet_console_told() {
  if (!fleet_active()) return true;
  Lock l;  // the task takes a report and queues its ack under it
  return !(fleet_busy(core) && core->kind == FLEET_CMD_BOARD) && !ackCount;
}

String fleet_command(const String &arg) {
  if (!core) return "err fleet link not running (no memory)";
  if (!arg.length()) {
    String url, key;
    {
      Lock l;
      url = cfgUrl;
      key = cfgKey;
    }
    char b[sizeof lastNote + 256];
    char u[200];
    fleet_json_str(u, sizeof u, url.c_str());
    char n[sizeof lastNote + 8];
    fleet_json_str(n, sizeof n, lastNote);
    snprintf(b, sizeof b, "ok {\"url\":%s,\"key\":\"%s\",\"active\":%d,\"link\":%s,\"v\":\"%s\"}", u,
             key.length() ? "set" : "none", fleet_active(), n, FLEET_LINK_VERSION);
    return b;
  }
  Preferences p;
  if (arg == "off") {
    if (p.begin("fleet", false)) { p.clear(); p.end(); }
    Lock l;
    cfgUrl = cfgKey = "";
    return "ok";
  }
  cJSON *j = cJSON_Parse(arg.c_str());
  const cJSON *u = j ? cJSON_GetObjectItemCaseSensitive(j, "url") : nullptr;
  const cJSON *k = j ? cJSON_GetObjectItemCaseSensitive(j, "key") : nullptr;
  const cJSON *nm = j ? cJSON_GetObjectItemCaseSensitive(j, "name") : nullptr;
  String url = cJSON_IsString(u) ? u->valuestring : "", key = cJSON_IsString(k) ? k->valuestring : "";
  String name = cJSON_IsString(nm) ? nm->valuestring : "";
  cJSON_Delete(j);
  name.trim();
  // The board's name (AirPlay and Bluetooth), so boards side by side tell apart in the iPhone's lists. Kept where
  // `flash.sh --name` keeps it (NVS "board"/"name", hid_bridge.ino boardName), so OTA updates keep it too.
  if (name.length()) {
    bool okName = name.length() <= 16;
    for (size_t i = 0; okName && i < name.length(); i++) okName = isalnum((unsigned char)name[i]) || name[i] == ' ';
    if (!okName) return "err name: 1-16 letters, digits and spaces";
  }
  while (url.endsWith("/")) url.remove(url.length() - 1);
  if ((!url.startsWith("https://") && !url.startsWith("http://")) || url.length() > 180 || key.length() < 8 ||
      key.length() > 128)
    return "err usage: fleet {\"url\":\"https://your-dashboard\",\"key\":\"<X-Device-Key, 8-128 chars>\"} | fleet off";
  if (!p.begin("fleet", false)) return "err could not open NVS";
  bool ok = p.putString("url", url) && p.putString("key", key);
  p.end();
  if (!ok) return "err could not save";
  {
    Lock l;
    cfgUrl = url;
    cfgKey = key;
  }
  beatSoon = true;
  board_log("fleet: server set to %s", url.c_str());
  String reply = url.startsWith("http://") ? "ok (plain http: the device key travels unencrypted; use https)" : "ok";
  // The fleet link runs only with Bluetooth input: a board still in USB input mode (every freshly flashed board) is
  // switched here, so the setup line is all it needs. In USB mode the board's mouse belongs to whatever it is plugged
  // into, so the app's pointer calibration moved the Mac's pointer instead of the iPhone's.
  bool restart = false;
  if (!hid_ble()) {
    if (!hid_mode_save(true)) return reply + ", but could not switch to Bluetooth input (hidmode ble)";
    board_log("fleet: switching to Bluetooth input, restarting");
    reply += ", Bluetooth input";
    restart = true;
  }
  if (name.length()) {
    Preferences b;
    bool same = false;
    if (b.begin("board", false)) {
      same = b.isKey("name") && b.getString("name") == name;
      if (!same) b.putString("name", name);
      b.end();
    }
    if (!same) {
      board_log("fleet: name set to %s, restarting", name.c_str());
      reply += ", name " + name;
      restart = true;
    }
  }
  if (restart) {
    restartAt = (millis() + 800) | 1;
    reply += ": restarting";
  }
  return reply;
}

#else  // other images: no fleet link
void fleet_begin(const String &) {}
void fleet_poll(bool, bool) {}
bool fleet_active() { return false; }
bool board_fleet_identity() { return false; }
String fleet_command(const String &) { return "err the fleet link is in the default (USB+BLE) image only"; }
bool fleet_app_line(const String &, const String &, String &) { return false; }
void fleet_app_log(const char *) {}
bool fleet_run_going() { return false; }
bool fleet_console_told() { return true; }
#endif
