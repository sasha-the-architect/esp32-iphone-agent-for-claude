// Host tests for the live feed's batches (src/video/live_batch.c): planned, read out in pieces, parsed back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hid_bridge/src/video/live_batch.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint8_t garena[1 << 20], tarena[1 << 16];
static gop_au gaus[512], taus[512];
static gop_buf gop, tail;
static const uint8_t CFG[] = {0, 0, 0, 1, 0x67, 0x64, 0, 0x28, 0, 0, 0, 1, 0x68, 0xee};

// AU k: start code, NAL header, then k-dependent bytes; sizes from tiny to several read pieces long.
static size_t make_au(uint8_t *out, int k, bool idr) {
  size_t n = idr ? 9000 : 40 + (size_t)(k * 997) % 3500;
  out[0] = out[1] = out[2] = 0, out[3] = 1, out[4] = idr ? 0x65 : 0x41;
  for (size_t i = 5; i < n; i++) out[i] = (uint8_t)(k * 31 + i);
  return n;
}
static void push(int k, bool idr) {
  static uint8_t b[10000];
  gop_push(&gop, b, make_au(b, k, idr), idr, (uint32_t)k * 166);
}
static bool copy_direct(void *ctx, const gop_read_au *au, size_t off, uint8_t *dst, size_t n) {
  (void)ctx;
  return gop_read_copy(&gop, &tail, au, off, dst, n);
}

// Reads a whole planned batch in pieces of odd sizes, then parses its frames: checks each against the AU it names.
static int got_aus, got_cfgs, next_k;
static size_t drain(live_batch *l, size_t size) {
  static uint8_t buf[300 * 1024];
  size_t at = 0, piece = 1;
  while (at < size) {
    size_t n = size - at < piece ? size - at : piece;
    CHECK(live_read(l, buf + at, n, copy_direct, NULL) == n);
    at += n;
    piece = piece * 7 % 1500 + 1;  // 1, 8, 57, 400, ...: header and data split anywhere
  }
  for (size_t o = 0; o + LIVE_HDR <= size;) {
    uint32_t len = buf[o] | buf[o + 1] << 8 | buf[o + 2] << 16 | (uint32_t)buf[o + 3] << 24;
    uint8_t flags = buf[o + 4];
    uint32_t ts = buf[o + 5] | buf[o + 6] << 8 | buf[o + 7] << 16 | (uint32_t)buf[o + 8] << 24;
    const uint8_t *d = buf + o + LIVE_HDR;
    if (flags & LIVE_CONFIG) {
      CHECK(len == sizeof CFG && !memcmp(d, CFG, len));
      got_cfgs++;
    } else {
      static uint8_t want[10000];
      bool idr = (flags & LIVE_IDR) != 0;
      size_t wn = make_au(want, next_k, idr);
      CHECK(len == wn && !memcmp(d, want, wn) && ts == (uint32_t)next_k * 166);
      next_k++;
      got_aus++;
    }
    o += LIVE_HDR + len;
    CHECK(o <= size);
  }
  return size;
}

static void test_stream(void) {
  live_batch *l = calloc(1, sizeof *l);
  int state;
  gop_init(&gop, garena, sizeof garena, gaus, 512);
  gop_init(&tail, tarena, sizeof tarena, taus, 512);
  CHECK(live_plan(l, &gop, &tail, false, false, 256 * 1024, &state) == 0 && state == LIVE_NONE);  // no video yet
  gop_set_config(&gop, CFG, sizeof CFG, 0);
  push(0, true);
  for (int k = 1; k < 200; k++) push(k, false);  // the stored GOP when the feed starts: a catch-up of ~360 KB

  // the catch-up comes in batches of at most the cap, the first one a new stream with the config
  size_t size = live_plan(l, &gop, &tail, false, false, 64 * 1024, &state);
  CHECK(size > 0 && size <= 64 * 1024 && l->start);
  drain(l, size);
  int batches = 1;
  while ((size = live_plan(l, &gop, &tail, false, false, 64 * 1024, &state))) {
    CHECK(!l->start && size <= 64 * 1024);
    drain(l, size);
    batches++;
  }
  CHECK(got_cfgs == 1 && got_aus == 200 && batches >= 5);

  // then only what is new, as it comes
  for (int k = 200; k < 230; k++) {
    push(k, false);
    if (k % 3 == 0) drain(l, live_plan(l, &gop, &tail, false, false, 64 * 1024, &state));
  }
  drain(l, live_plan(l, &gop, &tail, false, false, 64 * 1024, &state));
  CHECK(got_aus == 230 && !l->broken);

  // a new IDR: a new stream, config first
  next_k = 230;
  push(230, true);
  push(231, false);
  size = live_plan(l, &gop, &tail, false, false, 64 * 1024, &state);
  CHECK(l->start);
  drain(l, size);
  CHECK(got_cfgs == 2 && got_aus == 232);

  // an AU that goes between plan and read: zeros instead, and the next batch starts over
  push(232, false);
  size = live_plan(l, &gop, &tail, false, false, 64 * 1024, &state);
  push(233, true);  // a new GOP: AU 232 is gone
  static uint8_t buf[64 * 1024];
  CHECK(live_read(l, buf, size, copy_direct, NULL) == size && l->broken && !l->begun);
  size = live_plan(l, &gop, &tail, false, false, 64 * 1024, &state);
  CHECK(l->start && size > 0);
  free(l);
}

int main(void) {
  test_stream();
  if (failures) return 1;
  printf("live_batch: all tests passed\n");
  return 0;
}
