// See live_batch.h.
#include "live_batch.h"
#include <string.h>

size_t live_plan(live_batch *l, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed, size_t cap,
                 int *state) {
  l->start = l->with_cfg = l->broken = false;
  l->n = 0;
  l->item = 0;
  l->pos = 0;
  *state = LIVE_OK;
  size_t size = 0;
  if (!l->begun) {
    int got = gop_read_begin(&l->r, gop, tail, tail_live, tail_trimmed);
    l->with_cfg = l->begun = got == GOP_READ_OK;
    if (got == GOP_READ_NONE) *state = LIVE_NONE;
    if (got == GOP_READ_FROZEN) *state = LIVE_LOST;
  } else {
    int f = gop_read_follow(&l->r, gop, tail, tail_live, tail_trimmed);
    if (f == GOP_FOLLOW_RESTART) l->with_cfg = true;
    if (f == GOP_FOLLOW_LOST) { l->begun = false; *state = LIVE_LOST; }
  }
  if (l->with_cfg) {
    memcpy(l->cfg, gop->cfg, gop->cfg_len);
    l->cfg_len = gop->cfg_len;
    l->cfg_ts = gop->cfg_ts;
    l->start = true;
    l->item = -1;
    size = LIVE_HDR + l->cfg_len;
  }
  if (l->begun) {
    while (l->n < LIVE_MAX_AUS && cap > size + LIVE_HDR &&
           gop_read_next_au(&l->r, gop, tail, tail_live, cap - size - LIVE_HDR, &l->plan[l->n]))
      size += LIVE_HDR + l->plan[l->n++].len;
    // one AU bigger than a whole batch never goes: the stream waits for the next IDR
    if (l->r.blocked && !l->n && !l->with_cfg) { l->begun = false; *state = LIVE_LOST; }
    if (l->r.partial) l->begun = false;  // the next batch starts over
  }
  return size;
}

static void put32(uint8_t *p, uint32_t v) {
  p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}

size_t live_read(live_batch *l, uint8_t *dst, size_t n, live_copy_fn copy, void *ctx) {
  size_t out = 0;
  while (out < n && l->item < l->n) {
    bool cfg = l->item < 0;
    const gop_read_au *au = cfg ? NULL : &l->plan[l->item];
    uint32_t len = cfg ? (uint32_t)l->cfg_len : au->len;
    if (l->pos < LIVE_HDR) {
      uint8_t hdr[LIVE_HDR];
      put32(hdr, len);
      hdr[4] = cfg ? LIVE_CONFIG : au->idr ? LIVE_IDR : 0;
      put32(hdr + 5, cfg ? l->cfg_ts : au->ts);
      size_t k = n - out < LIVE_HDR - l->pos ? n - out : LIVE_HDR - l->pos;
      memcpy(dst + out, hdr + l->pos, k);
      l->pos += k;
      out += k;
      continue;
    }
    size_t at = l->pos - LIVE_HDR, k = n - out < len - at ? n - out : len - at;
    if (cfg) {
      memcpy(dst + out, l->cfg + at, k);
    } else if (!copy(ctx, au, at, dst + out, k)) {
      memset(dst + out, 0, k);  // gone meanwhile: zeros; the next batch restarts
      l->broken = true;
      l->begun = false;
    }
    l->pos += k;
    out += k;
    if (l->pos == LIVE_HDR + len) l->item++, l->pos = 0;
  }
  if (out < n) memset(dst + out, 0, n - out), out = n;  // never: the plan fixed the length
  return out;
}
