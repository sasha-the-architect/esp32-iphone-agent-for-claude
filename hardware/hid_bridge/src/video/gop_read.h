// Reading the stored video as one H.264 stream for an upload (the fleet link's `snap`, video_link.cpp): SPS/PPS,
// every AU since the latest IDR, and past a full (frozen) GOP its tail. Plain C on the caller's buffers, called
// under the caller's lock, so it can be unit-tested on the host.
#pragma once
#include "gop.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GOP_READ_OK, GOP_READ_NONE, GOP_READ_FROZEN };
// gop_read_follow: more AUs to read; nothing new; a new GOP (read from its IDR on, SPS/PPS first); frames were lost
// (the stream cannot go on until the next IDR).
enum { GOP_FOLLOW_MORE, GOP_FOLLOW_NONE, GOP_FOLLOW_RESTART, GOP_FOLLOW_LOST };

typedef struct {
  uint32_t gen, end_id, last_id, tail_first_id, tail_end_id, last_tail_id;
  bool use_tail, in_tail, started, tail_started;
  bool partial;  // the GOP moved on (a new IDR) or the tail dropped AUs before they were read: the end is missing
  size_t size;   // config + every AU in the stream when it began (squeezed AUs make the real stream shorter)
  size_t largest;
  int aus;       // AUs read so far
  bool blocked;  // the next AU is longer than the cap given to gop_read_next: not read (the caller decides)
  bool last_idr; // the AU gop_read_next returned last: an IDR, and its timestamp
  uint32_t last_ts;
} gop_read;

// One AU of the stream, by id: copied out with gop_read_copy a piece at a time, so a reader needs no buffer the size
// of an AU (PSRAM is short while mirroring: AirPlay closes the mirroring when it cannot get room for a packet).
typedef struct {
  uint32_t gen, id, len, ts;
  bool tail;  // in the tail, not the GOP
  bool idr;
} gop_read_au;

// GOP_READ_NONE: nothing decodable yet (no IDR or no SPS/PPS); GOP_READ_FROZEN: the GOP is full and its tail lost
// AUs (or never started), so nothing decodes to now.
int gop_read_begin(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed);
// The next AU (into the arena: copy it before the lock goes), NULL at the end or when the rest is gone (partial).
// An AU longer than cap is not read: NULL with blocked set (a later call with more room reads it).
const uint8_t *gop_read_next(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, size_t cap,
                             size_t *len);

// As gop_read_next, but names the AU instead of pointing into the arena.
bool gop_read_next_au(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, size_t cap,
                      gop_read_au *au);
// Copies n bytes of au from byte off into dst. False when the AU is no longer stored (a new GOP, squeezed out of the
// GOP, dropped from the tail): its arena may have moved since gop_read_next_au, so it is found again by id.
bool gop_read_copy(const gop_buf *gop, const gop_buf *tail, const gop_read_au *au, size_t off, uint8_t *dst,
                   size_t n);

// The live feed: past the end gop_read_next reached, takes in what came since (GOP_FOLLOW_MORE). A new IDR restarts r
// on the new GOP (GOP_FOLLOW_RESTART: send SPS/PPS again); a GOP that filled goes on in its tail; frames that went
// before they were read give GOP_FOLLOW_LOST until the next IDR.
int gop_read_follow(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed);

#ifdef __cplusplus
}
#endif
