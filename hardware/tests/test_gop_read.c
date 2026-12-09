// Host tests for the stored-video reader (src/video/gop_read.c): what the fleet link uploads for `snap`.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hid_bridge/src/video/gop_read.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint8_t garena[4096], tarena[4096];
static gop_au gaus[64], taus[64];
static gop_buf gop, tail;

static const uint8_t CFG[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x68, 0xce};

// An AU: start code, NAL header (0x65 IDR, 0x41 reference P, 0x01 unreferenced P), then n bytes of tag.
static size_t au(uint8_t *out, uint8_t nal, uint8_t tag, size_t n) {
  out[0] = out[1] = out[2] = 0, out[3] = 1, out[4] = nal;
  memset(out + 5, tag, n);
  return 5 + n;
}
static void push(uint8_t nal, uint8_t tag, size_t n) {
  uint8_t b[512];
  gop_push(&gop, b, au(b, nal, tag, n), nal == 0x65, 0);
}
static void ring(uint8_t tag, size_t n) {
  uint8_t b[512];
  gop_append_ring(&tail, b, au(b, 0x41, tag, n), 0);
}

static void fresh(size_t gcap, size_t tcap) {
  gop_init(&gop, garena, gcap, gaus, 64);
  gop_init(&tail, tarena, tcap, taus, 64);
  gop_set_config(&gop, CFG, sizeof CFG, 0);
}

// Reads the whole stream the way the board does: the config, then AU after AU. Returns the tags in order.
static int read_all(gop_read *r, char *tags, bool tail_live) {
  int n = 0;
  size_t len;
  const uint8_t *p;
  while ((p = gop_read_next(r, &gop, &tail, tail_live, 4096, &len))) tags[n++] = (char)p[5];
  tags[n] = 0;
  return n;
}

static void test_nothing_yet(void) {
  gop_read r;
  fresh(sizeof garena, sizeof tarena);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_NONE);  // no IDR yet
  push(0x41, 'p', 4);  // a P-frame before any IDR is dropped
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_NONE);
  gop_set_config(&gop, CFG, 0, 0);
  push(0x65, 'I', 8);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_NONE);  // no SPS/PPS
}

static void test_gop_up_to_now(void) {
  gop_read r;
  char tags[80];
  fresh(sizeof garena, sizeof tarena);
  push(0x65, 'I', 100);
  push(0x41, 'a', 10);
  push(0x41, 'b', 20);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(r.size == sizeof CFG + 105 + 15 + 25 && r.largest == 105);
  push(0x41, 'c', 5);  // after the read began: not in the stream (its size was set)
  CHECK(read_all(&r, tags, false) == 3 && !strcmp(tags, "Iab") && !r.partial && r.aus == 3);
  size_t len;
  CHECK(!gop_read_next(&r, &gop, &tail, false, 4096, &len));  // the end stays the end
}

static void test_new_idr_mid_read(void) {
  gop_read r;
  size_t len;
  fresh(sizeof garena, sizeof tarena);
  push(0x65, 'I', 50);
  push(0x41, 'a', 10);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(gop_read_next(&r, &gop, &tail, false, 4096, &len));
  push(0x65, 'J', 50);  // a new GOP: 'a' went with the old one
  CHECK(!gop_read_next(&r, &gop, &tail, false, 4096, &len) && r.partial && r.aus == 1);
}

static void test_squeeze_mid_read(void) {
  gop_read r;
  char tags[80];
  size_t len;
  fresh(400, sizeof tarena);
  push(0x65, 'I', 60);
  for (char t = 'a'; t <= 'f'; t++) push(0x01, t, 30);  // unreferenced P-frames: 65 + 6 * 35 = 275 of 400
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(gop_read_next(&r, &gop, &tail, false, 4096, &len) && gop_read_next(&r, &gop, &tail, false, 4096, &len));
  uint32_t squeezes = gop.squeezes;
  for (char t = 'g'; t <= 'j'; t++) push(0x01, t, 30);  // full: drops the unreferenced AUs but the newest
  CHECK(gop.squeezes != squeezes);
  // 'b'..'f' were squeezed out: nothing of them is read again or out of order, and nothing after 'f' is read
  int n = read_all(&r, tags, false);
  CHECK(n == 0 && !r.partial);
}

static void test_frozen_with_tail(void) {
  gop_read r;
  char tags[80];
  fresh(200, sizeof tarena);
  push(0x65, 'I', 100);
  push(0x41, 'a', 40);
  push(0x41, 'b', 60);  // does not fit: the GOP freezes at 'a'
  CHECK(gop.frozen);
  ring('b', 60);  // the tail: every AU since (the first tail AU has id 0)
  ring('c', 10);
  CHECK(gop_read_begin(&r, &gop, &tail, true, false) == GOP_READ_OK && r.use_tail);
  CHECK(r.size == sizeof CFG + 105 + 45 + 65 + 15);
  ring('d', 10);  // after the read began: not in the stream
  CHECK(read_all(&r, tags, true) == 4 && !strcmp(tags, "Iabc") && !r.partial);

  // the ring dropped AUs before they were read: everything after them is undecodable
  fresh(200, 100);
  push(0x65, 'I', 100);
  push(0x41, 'a', 40);
  push(0x41, 'b', 60);
  ring('b', 30);
  ring('c', 30);
  CHECK(gop_read_begin(&r, &gop, &tail, true, false) == GOP_READ_OK);
  ring('d', 30);  // full: drops 'b' and 'c'
  CHECK(read_all(&r, tags, true) == 2 && !strcmp(tags, "Ia") && r.partial);

  // a tail that broke, or never got the AUs right after the freeze: nothing decodes to now
  CHECK(gop_read_begin(&r, &gop, &tail, true, true) == GOP_READ_FROZEN);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_FROZEN);
}

// Reads what follow made readable, with a cap: the tags in order.
static int read_cap(gop_read *r, char *tags, bool tail_live, size_t cap) {
  int n = 0;
  size_t len;
  const uint8_t *p;
  while ((p = gop_read_next(r, &gop, &tail, tail_live, cap, &len))) tags[n++] = (char)p[5];
  tags[n] = 0;
  return n;
}

static void test_follow(void) {
  gop_read r;
  char tags[80];
  fresh(400, 100);
  push(0x65, 'I', 50);
  push(0x41, 'a', 10);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(read_all(&r, tags, false) == 2 && !strcmp(tags, "Ia") && r.last_idr == false);
  CHECK(gop_read_follow(&r, &gop, &tail, false, false) == GOP_FOLLOW_NONE);  // nothing new yet
  push(0x41, 'b', 10);
  push(0x41, 'c', 10);
  CHECK(gop_read_follow(&r, &gop, &tail, false, false) == GOP_FOLLOW_MORE);
  CHECK(read_all(&r, tags, false) == 2 && !strcmp(tags, "bc"));

  // an AU that does not fit the room left is not read now, and not lost
  push(0x41, 'd', 60);
  CHECK(gop_read_follow(&r, &gop, &tail, false, false) == GOP_FOLLOW_MORE);
  CHECK(read_cap(&r, tags, false, 40) == 0 && r.blocked && !r.partial);
  CHECK(read_cap(&r, tags, false, 4096) == 1 && !strcmp(tags, "d") && !r.blocked);

  // a new IDR: start over on the new GOP, from its IDR
  push(0x65, 'J', 50);
  push(0x41, 'e', 10);
  CHECK(gop_read_follow(&r, &gop, &tail, false, false) == GOP_FOLLOW_RESTART);
  CHECK(read_all(&r, tags, false) == 2 && !strcmp(tags, "Je"));

  // the GOP fills: the stream goes on in the tail, from its first AU
  push(0x41, 'f', 200);  // 55 + 15 + 205 = 275 of 400
  push(0x41, 'g', 200);  // does not fit: frozen at 'f'
  CHECK(gop.frozen);
  ring('g', 20);
  CHECK(gop_read_follow(&r, &gop, &tail, true, false) == GOP_FOLLOW_MORE);  // 'f' first
  CHECK(read_all(&r, tags, true) == 1 && !strcmp(tags, "f"));
  CHECK(gop_read_follow(&r, &gop, &tail, true, false) == GOP_FOLLOW_MORE);  // then the tail
  CHECK(read_all(&r, tags, true) == 1 && !strcmp(tags, "g"));
  ring('h', 20);
  CHECK(gop_read_follow(&r, &gop, &tail, true, false) == GOP_FOLLOW_MORE);
  CHECK(read_all(&r, tags, true) == 1 && !strcmp(tags, "h"));
  CHECK(gop_read_follow(&r, &gop, &tail, true, false) == GOP_FOLLOW_NONE);

  // the ring drops AUs the feed has not read: lost until the next IDR
  for (char t = 'i'; t <= 'm'; t++) ring(t, 20);  // 100-byte ring: 'i' goes before it is read
  CHECK(gop_read_follow(&r, &gop, &tail, true, true) == GOP_FOLLOW_MORE);
  CHECK(read_all(&r, tags, true) == 0 && r.partial);
  CHECK(gop_read_follow(&r, &gop, &tail, true, true) == GOP_FOLLOW_LOST);
  push(0x65, 'K', 30);
  CHECK(gop_read_follow(&r, &gop, &tail, false, false) == GOP_FOLLOW_RESTART);
  CHECK(read_all(&r, tags, false) == 1 && !strcmp(tags, "K") && r.last_idr);

  // a GOP that filled before the feed reached the tail, after the ring dropped its start: lost
  fresh(200, 60);
  push(0x65, 'I', 100);
  push(0x41, 'a', 40);
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(read_all(&r, tags, false) == 2);
  push(0x41, 'b', 60);  // freezes
  ring('b', 30);
  ring('c', 30);  // 60-byte ring: drops 'b'
  CHECK(gop_read_follow(&r, &gop, &tail, true, true) == GOP_FOLLOW_LOST);
}

static void test_copy_by_id(void) {
  gop_read r;
  gop_read_au a, b;
  uint8_t piece[64];
  fresh(400, 100);
  push(0x65, 'I', 50);
  for (char t = 'a'; t <= 'c'; t++) push(0x01, t, 30);  // unreferenced: a squeeze can drop them
  CHECK(gop_read_begin(&r, &gop, &tail, false, false) == GOP_READ_OK);
  CHECK(gop_read_next_au(&r, &gop, &tail, false, 4096, &a) && a.idr && a.len == 55 && !a.tail);
  CHECK(gop_read_next_au(&r, &gop, &tail, false, 4096, &b) && !b.idr && b.len == 35);
  // in pieces: the start code and NAL header, then the payload
  CHECK(gop_read_copy(&gop, &tail, &a, 0, piece, 5) && piece[3] == 1 && piece[4] == 0x65);
  CHECK(gop_read_copy(&gop, &tail, &a, 5, piece, 50) && piece[0] == 'I' && piece[49] == 'I');
  CHECK(!gop_read_copy(&gop, &tail, &a, 40, piece, 20));  // past its end
  // a squeeze moves the arena: 'a' is gone, the IDR is found again where it went
  for (char t = 'd'; t <= 'm'; t++) push(0x01, t, 30);
  CHECK(gop.squeezes > 0);
  CHECK(!gop_read_copy(&gop, &tail, &b, 0, piece, 5));
  CHECK(gop_read_copy(&gop, &tail, &a, 5, piece, 1) && piece[0] == 'I');
  // a new GOP: ids start over, so nothing of the old one is copied, even with the same id
  push(0x65, 'J', 50);
  CHECK(!gop_read_copy(&gop, &tail, &a, 5, piece, 1));

  // the tail: an AU the ring dropped is gone
  fresh(200, 60);
  push(0x65, 'I', 100);
  push(0x41, 'a', 40);
  push(0x41, 'b', 60);  // freezes
  ring('b', 20);
  CHECK(gop_read_begin(&r, &gop, &tail, true, false) == GOP_READ_OK);
  CHECK(gop_read_next_au(&r, &gop, &tail, true, 4096, &a) && gop_read_next_au(&r, &gop, &tail, true, 4096, &a));
  CHECK(gop_read_next_au(&r, &gop, &tail, true, 4096, &b) && b.tail && b.len == 25);
  CHECK(gop_read_copy(&gop, &tail, &b, 5, piece, 20) && piece[0] == 'b');
  ring('c', 20);
  ring('d', 20);  // 60-byte ring: drops 'b'
  CHECK(!gop_read_copy(&gop, &tail, &b, 5, piece, 20));
}

int main(void) {
  test_copy_by_id();
  test_follow();
  test_nothing_yet();
  test_gop_up_to_now();
  test_new_idr_mid_read();
  test_squeeze_mid_read();
  test_frozen_with_tail();
  if (failures) return 1;
  printf("gop_read: all tests passed\n");
  return 0;
}
