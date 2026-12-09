// See gop_read.h.
#include "gop_read.h"
#include <string.h>

// The first AU whose id is at least id (n if none). Not gop_after(id - 1): the first tail AU can have id 0.
static int first_from(const gop_buf *g, uint32_t id) {
  int i = g->n;
  while (i > 0 && g->aus[i - 1].id >= id) i--;
  return i;
}

int gop_read_begin(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed) {
  memset(r, 0, sizeof *r);
  if (gop->wait_idr || !gop->n || !gop->cfg_len) return GOP_READ_NONE;
  // A full GOP decodes to its last AU only; its tail (every AU since) brings it to now, unless the ring dropped some.
  bool with_tail = gop->frozen && tail_live && !tail_trimmed && tail->n > 0;
  if (gop->frozen && !with_tail) return GOP_READ_FROZEN;
  r->gen = gop->gen;
  r->size = r->largest = gop->cfg_len;
  for (int i = 0; i < gop->n; i++) {
    r->size += gop->aus[i].len;
    if (gop->aus[i].len > r->largest) r->largest = gop->aus[i].len;
  }
  r->end_id = gop->aus[gop->n - 1].id;
  r->use_tail = with_tail;
  if (with_tail) {
    for (int i = 0; i < tail->n; i++) {
      r->size += tail->aus[i].len;
      if (tail->aus[i].len > r->largest) r->largest = tail->aus[i].len;
    }
    r->tail_first_id = tail->aus[0].id;
    r->tail_end_id = tail->aus[tail->n - 1].id;
  }
  return GOP_READ_OK;
}

bool gop_read_next_au(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, size_t cap,
                      gop_read_au *au) {
  r->blocked = false;
  if (r->partial) return false;
  if (gop->gen != r->gen) {  // a new IDR: the AUs still to read went with the old GOP
    r->partial = true;
    return false;
  }
  if (!r->in_tail) {
    // by id, not index: a squeeze (unreferenced AUs dropped) moves the indexes, and those AUs need not be read
    int i = r->started ? gop_after(gop, r->last_id) : 0;
    if (i < gop->n && gop->aus[i].id <= r->end_id) {
      if (gop->aus[i].len > cap) { r->blocked = true; return false; }
      r->last_id = gop->aus[i].id;
      r->started = true;
      r->aus++;
      r->last_idr = gop->aus[i].idr;
      r->last_ts = gop->aus[i].ts;
      *au = (gop_read_au){gop->gen, gop->aus[i].id, gop->aus[i].len, gop->aus[i].ts, false, gop->aus[i].idr};
      return true;
    }
    if (!r->use_tail) return false;
    r->in_tail = true;
  }
  // the tail goes on AU after AU: an AU the ring dropped before it was read breaks every frame after it
  uint32_t want = r->tail_started ? r->last_tail_id + 1 : r->tail_first_id;
  if (want > r->tail_end_id) return false;
  int i = tail_live ? first_from(tail, want) : tail->n;
  if (i >= tail->n || tail->aus[i].id != want) {
    r->partial = true;
    return false;
  }
  if (tail->aus[i].len > cap) { r->blocked = true; return false; }
  r->last_tail_id = want;
  r->tail_started = true;
  r->aus++;
  r->last_idr = false;
  r->last_ts = tail->aus[i].ts;
  *au = (gop_read_au){gop->gen, want, tail->aus[i].len, tail->aus[i].ts, true, false};
  return true;
}

static int find_id(const gop_buf *g, uint32_t id) {
  int i = first_from(g, id);
  return i < g->n && g->aus[i].id == id ? i : -1;
}

bool gop_read_copy(const gop_buf *gop, const gop_buf *tail, const gop_read_au *au, size_t off, uint8_t *dst,
                   size_t n) {
  if (gop->gen != au->gen) return false;  // ids start over with each GOP
  const gop_buf *g = au->tail ? tail : gop;
  int i = find_id(g, au->id);
  if (i < 0 || g->aus[i].len != au->len || off + n > au->len) return false;
  memcpy(dst, g->arena + g->aus[i].off + off, n);
  return true;
}

const uint8_t *gop_read_next(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, size_t cap,
                             size_t *len) {
  gop_read_au au;
  if (!gop_read_next_au(r, gop, tail, tail_live, cap, &au)) return NULL;
  const gop_buf *g = au.tail ? tail : gop;
  int i = find_id(g, au.id);  // just found: always there
  *len = au.len;
  return g->arena + g->aus[i].off;
}

int gop_read_follow(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed) {
  if (gop->gen != r->gen) {  // a new IDR: start over on the new GOP (the old one's rest is gone)
    if (gop_read_begin(r, gop, tail, tail_live, tail_trimmed) != GOP_READ_OK) {
      r->gen = gop->gen - 1;  // still not this generation: try again on the next call
      return GOP_FOLLOW_NONE;
    }
    return GOP_FOLLOW_RESTART;
  }
  if (r->partial) return GOP_FOLLOW_LOST;
  if (!r->use_tail) {
    if (gop->n && gop->aus[gop->n - 1].id > r->end_id) {
      r->end_id = gop->aus[gop->n - 1].id;
      return GOP_FOLLOW_MORE;
    }
    if (!gop->frozen) return GOP_FOLLOW_NONE;
    // Full: the AUs since are in the tail, from its first one, unless the ring already dropped some
    if (!tail_live || tail_trimmed) { r->partial = true; return GOP_FOLLOW_LOST; }
    if (!tail->n) return GOP_FOLLOW_NONE;
    r->use_tail = true;
    r->tail_first_id = tail->aus[0].id;
    r->tail_end_id = tail->aus[tail->n - 1].id;
    return GOP_FOLLOW_MORE;
  }
  if (!tail_live) { r->partial = true; return GOP_FOLLOW_LOST; }
  if (tail->n && tail->aus[tail->n - 1].id > r->tail_end_id) {
    r->tail_end_id = tail->aus[tail->n - 1].id;
    return GOP_FOLLOW_MORE;
  }
  return GOP_FOLLOW_NONE;
}
