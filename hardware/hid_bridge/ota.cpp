#include "ota.h"
#include <Update.h>
#include <esp_ota_ops.h>
#include "ota_image.h"
#include "lwip/sockets.h"
#include "wifi_video.h"
#include "logbuf.h"
#include <esp_random.h>
#include "mbedtls/sha256.h"
#include "src/net/lan_lock.h"
#include <freertos/stream_buffer.h>
#include <esp_heap_caps.h>

const uint16_t PORT = 7300;
const int IDLE_MS = 5000;  // no bytes for this long: the app is gone

static volatile bool busy, listening;  // listening: the on-demand listener runs (ota_open)

#ifdef M5_STOPWATCH
static bool imageFits(const uint8_t *p, size_t n) { return stopwatch_ota_app(p, n); }
#else
static bool imageFits(const uint8_t *p, size_t n) { return usb_ota_app(p, n); }
#endif

// Keep the image until it proves itself (see ota_confirm); the core would mark it good at boot otherwise.
// extern "C": the core's weak default is C, and a C++ definition (mangled) silently didn't replace it, so a
// broken image was confirmed at boot and boot-looped instead of rolling back (2026-10-19).
extern "C" bool verifyRollbackLater() { return true; }

static void reply(int c, const char *s) { send(c, s, strlen(s), 0); }

static void fail(int c, const char *why) {
  if (Update.isRunning()) Update.abort();
  char s[96];
  snprintf(s, sizeof s, "err %s\n", why);
  reply(c, s);
  board_log("ota: %s", why);
}

static bool readLine(int c, char *buf, size_t cap) {
  size_t n = 0;
  while (n + 1 < cap) {
    char ch;
    if (recv(c, &ch, 1, 0) != 1) return false;
    if (ch == '\n') break;
    buf[n++] = ch;
  }
  buf[n] = 0;
  return n + 1 < cap;
}

// Two headers. "ota <token> <size> <md5>": the token in the clear, fine on the board's own hotspot, refused under
// the LAN lock. Or "chal" (answered "chal <nonce>"), then "ota2 <size> <sha256> <hmac>" with
// hmac = HMAC-SHA256(token, "ota <nonce> <size> <sha256>"): the token never travels and the image is checked
// against the SHA-256 it signed before the board boots it (src/net/lan_lock.h).
static void session(int c) {
  timeval tv = {IDLE_MS / 1000, 0};
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  char head[192], tok[40], md5[40], sha[72], mac[72], nonce[LAN_NONCE_HEX + 1] = "";
  unsigned long size = 0;
  if (!readLine(c, head, sizeof head)) return fail(c, "usage: ota <token> <size> <md5>");
  if (!strcmp(head, "chal")) {
    uint8_t r[16];
    esp_fill_random(r, sizeof r);
    lan_nonce(nonce, r);
    char line[8 + LAN_NONCE_HEX];
    snprintf(line, sizeof line, "chal %s\n", nonce);
    reply(c, line);
    if (!readLine(c, head, sizeof head)) return fail(c, "usage: ota2 <size> <sha256> <hmac>");
  }
  bool signedImage = !strncmp(head, "ota2 ", 5);
  if (signedImage) {
    if (!nonce[0] || sscanf(head, "ota2 %lu %71s %71s", &size, sha, mac) != 3 || strlen(sha) != 64)
      return fail(c, "usage: chal, then ota2 <size> <sha256> <hmac>");
    char msg[160];
    snprintf(msg, sizeof msg, "ota %s %lu %s", nonce, size, sha);
    if (!lan_mac_ok(wv_token().c_str(), msg, mac)) return fail(c, "wrong token");
  } else {
    if (sscanf(head, "ota %39s %lu %39s", tok, &size, md5) != 3) return fail(c, "usage: ota <token> <size> <md5>");
    if (lan_locked()) return fail(c, "use chal and ota2 on this network");
    if (wv_token() != tok) return fail(c, "wrong token");
    if (strlen(md5) != 32) return fail(c, "bad md5");
  }
  if (size < USB_APP_PREFIX_SIZE) return fail(c, "short image");
  if (!Update.begin(size, U_FLASH)) return fail(c, Update.errorString());
  if (!signedImage) Update.setMD5(md5);
  static mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  mbedtls_sha256_starts(&hash, 0);
  busy = true;
  reply(c, "ok\n");
  board_log("ota: receiving %lu bytes", size);
// In PSRAM for this session only: 4 KB of internal RAM is a lot on the StopWatch and in the USB+BLE image's BLE
// mode (Update copies it on). Static, it sat in internal RAM for good.
#if defined(M5_STOPWATCH) || defined(HID_DUAL)
  struct Buf {
    uint8_t *p = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    ~Buf() { heap_caps_free(p); }
  } held;
  if (!held.p) { busy = false; return fail(c, "no memory"); }
  uint8_t *buf = held.p;
  const size_t BUF = 4096;
#else
  static uint8_t buf[4096];
  const size_t BUF = sizeof buf;
#endif
  // Check the chip, flash layout and input transport before writing to the OTA slot.
  uint8_t header[USB_APP_PREFIX_SIZE];
  size_t got = 0;
  while (got < sizeof header) {
    int n = recv(c, header + got, sizeof header - got, 0);
    if (n <= 0) { busy = false; return fail(c, "connection lost"); }
    got += n;
  }
  if (!imageFits(header, got)) { busy = false; return fail(c, "wrong board image"); }
  if (Update.write(header, sizeof header) != sizeof header) {
    busy = false; return fail(c, Update.errorString());
  }
  if (signedImage) mbedtls_sha256_update(&hash, header, sizeof header);
  while (got < size) {
    int n = recv(c, buf, size - got < BUF ? size - got : BUF, 0);
    if (n <= 0) { busy = false; return fail(c, "connection lost"); }
    if (Update.write(buf, n) != (size_t)n) { busy = false; return fail(c, Update.errorString()); }
    if (signedImage) mbedtls_sha256_update(&hash, buf, n);
    got += n;
  }
  if (signedImage) {
    uint8_t d[32];
    char got[65];
    mbedtls_sha256_finish(&hash, d);
    for (int i = 0; i < 32; i++) sprintf(got + 2 * i, "%02x", d[i]);
    if (strcasecmp(got, sha)) { busy = false; return fail(c, "image does not match its sha256"); }
  }
  mbedtls_sha256_free(&hash);
  if (!Update.end()) { busy = false; return fail(c, Update.errorString()); }  // includes the MD5 check (ota)
  reply(c, "done\n");
  board_log("ota: done, rebooting");
  delay(500);
  ESP.restart();
}

static void otaTask(void *arg) {
  bool once = arg != nullptr;  // ota_open: until OTA_OPEN_MS pass without a session
  int srv = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(PORT);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  int one = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (srv < 0 || bind(srv, (sockaddr *)&addr, sizeof addr) < 0 || listen(srv, 1) < 0) {
    board_log("ota: listen failed");
    if (srv >= 0) close(srv);
    listening = false;
    vTaskDelete(NULL);
  }
  if (once) {
    timeval tv = {1, 0};  // accept() wakes each second to look at the time
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  }
  uint32_t until = millis() + OTA_OPEN_MS;
  for (;;) {
    int c = accept(srv, NULL, NULL);
    if (c < 0) {
      if (once && (int32_t)(millis() - until) >= 0) break;
      continue;
    }
    session(c);
    busy = false;
    close(c);
    until = millis() + OTA_OPEN_MS;
  }
  close(srv);
  board_log("ota: listener closed (%u s without an update)", (unsigned)(OTA_OPEN_MS / 1000));
  listening = false;
  vTaskDelete(NULL);
}

const char *ota_open() {
  if (listening) return "";
  size_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (heap < OTA_HEAP_MIN) {
    board_log("ota: not started, internal heap %u < %u", (unsigned)heap, (unsigned)OTA_HEAP_MIN);
    return "low memory, try again";
  }
  listening = true;
  if (xTaskCreatePinnedToCore(otaTask, "ota", 6144, (void *)1, 2, NULL, 1) != pdPASS) {
    listening = false;
    return "no task";
  }
  board_log("ota: listening on %u for %u s (internal heap %u -> %u)", PORT, (unsigned)(OTA_OPEN_MS / 1000),
            (unsigned)heap, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return "";
}

static const char *stateName(esp_ota_img_states_t s) {
  switch (s) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "undefined";
  }
}

void ota_log_slots() {
  const esp_partition_t *run = esp_ota_get_running_partition(), *other = esp_ota_get_next_update_partition(NULL);
  esp_ota_img_states_t a = ESP_OTA_IMG_UNDEFINED, b = ESP_OTA_IMG_UNDEFINED;
  esp_ota_get_state_partition(run, &a);
  if (other) esp_ota_get_state_partition(other, &b);
  board_log("ota: running %s (%s), other %s (%s)", run->label, stateName(a), other ? other->label : "-", stateName(b));
}

bool ota_begin() {
  ota_log_slots();
  return xTaskCreatePinnedToCore(otaTask, "ota", 6144, NULL, 2, NULL, 1) == pdPASS;
}

bool ota_busy() { return busy; }

void ota_confirm() {
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK) return;
  if (state != ESP_OTA_IMG_PENDING_VERIFY) return;
  esp_ota_mark_app_valid_cancel_rollback();
  board_log("ota: new firmware confirmed");
}

bool ota_pending() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_rollback() {
  if (!ota_pending()) return;
  board_log("ota: the new firmware never reached the dashboard; going back to the previous one");
  delay(200);
  esp_ota_mark_app_invalid_rollback_and_reboot();
}

// ---- the fleet link's update (ota.h) ----

static const size_t WRITER_STORE = 16 * 1024;  // bytes in flight between the link and the writer (PSRAM)

struct OtaWriter {
  StreamBufferHandle_t sb;
  StaticStreamBuffer_t ctrl;
  uint8_t *store;
  size_t size;
  volatile bool failed;
  volatile int decision;  // 0 not yet, 1 commit, -1 throw away
  char err[96];
  SemaphoreHandle_t done;
};

static void writerFail(OtaWriter *w, const char *why) {
  if (!w->failed) snprintf(w->err, sizeof w->err, "%s", why);
  w->failed = true;
}

static void writerTask(void *arg) {
  OtaWriter *w = (OtaWriter *)arg;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
  uint8_t header[USB_APP_PREFIX_SIZE];
  size_t got = 0, have = 0;
  bool begun = false;
  if (!buf) writerFail(w, "no memory");
  else if (!Update.begin(w->size, U_FLASH)) writerFail(w, Update.errorString());
  else begun = true;
  busy = begun;
  while (!w->failed && got < w->size) {
    size_t n = xStreamBufferReceive(w->sb, buf, 4096, pdMS_TO_TICKS(500));
    if (!n) {
      if (w->decision) writerFail(w, "the download stopped");
      continue;
    }
    if (have < sizeof header) {  // the board it is for, before any of it is written
      size_t k = min(n, sizeof header - have);
      memcpy(header + have, buf, k);
      have += k;
      if (have == sizeof header && !imageFits(header, have)) { writerFail(w, "wrong board image"); break; }
    }
    if (Update.write(buf, n) != n) { writerFail(w, Update.errorString()); break; }
    got += n;
  }
  while (!w->failed && !w->decision) vTaskDelay(pdMS_TO_TICKS(10));
  if (!w->failed && w->decision > 0) {
    if (!Update.end()) writerFail(w, Update.errorString());  // sets the boot slot
  } else if (begun && Update.isRunning()) {
    Update.abort();
  }
  busy = false;
  if (buf) heap_caps_free(buf);
  xSemaphoreGive(w->done);
  vTaskDelete(NULL);
}

OtaWriter *ota_writer_start(size_t size, String &err) {
  if (busy) { err = "an update is already running"; return nullptr; }
  size_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (heap < OTA_HEAP_MIN) { err = "low memory (internal heap " + String((unsigned)heap) + "), try again"; return nullptr; }
  OtaWriter *w = (OtaWriter *)heap_caps_calloc(1, sizeof(OtaWriter), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t *store = (uint8_t *)heap_caps_malloc(WRITER_STORE + 1, MALLOC_CAP_SPIRAM);
  SemaphoreHandle_t done = xSemaphoreCreateBinary();
  if (!w || !store || !done) {
    heap_caps_free(w); heap_caps_free(store);
    if (done) vSemaphoreDelete(done);
    err = "no memory";
    return nullptr;
  }
  w->store = store;
  w->size = size;
  w->done = done;
  w->sb = xStreamBufferCreateStatic(WRITER_STORE, 1, store, &w->ctrl);
  // Stack in internal RAM: flash writes turn the PSRAM cache off.
  if (!w->sb || xTaskCreatePinnedToCore(writerTask, "ota-w", 6144, w, 2, NULL, 0) != pdPASS) {
    vSemaphoreDelete(done); heap_caps_free(store); heap_caps_free(w);
    err = "no task";
    return nullptr;
  }
  board_log("ota: installing %u bytes from the dashboard", (unsigned)size);
  return w;
}

bool ota_writer_put(OtaWriter *w, const uint8_t *p, size_t n) {
  while (n && !w->failed) {
    size_t k = xStreamBufferSend(w->sb, p, n, pdMS_TO_TICKS(500));
    p += k;
    n -= k;
  }
  return !w->failed;
}

bool ota_writer_finish(OtaWriter *w, bool commit, String &err) {
  w->decision = commit ? 1 : -1;
  bool ended = xSemaphoreTake(w->done, pdMS_TO_TICKS(60000)) == pdTRUE;
  bool ok = ended && !w->failed && commit;
  if (!ended) err = "the writer did not finish";  // never seen; it is left alone rather than freed under it
  else if (w->failed) err = w->err;
  if (ended) {
    vStreamBufferDelete(w->sb);
    vSemaphoreDelete(w->done);
    heap_caps_free(w->store);
    heap_caps_free(w);
  }
  if (ok) board_log("ota: the new firmware is in; it boots next");
  return ok;
}
