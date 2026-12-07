// Reading the stored video as one H.264 stream for an upload (the fleet link's `snap`, video_link.cpp): SPS/PPS,
// every AU since the latest IDR, and past a full (frozen) GOP its tail. Plain C on the caller's buffers, called
// under the caller's lock, so it can be unit-tested on the host.
#pragma once
#include "gop.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GOP_READ_OK, GOP_READ_NONE, GOP_READ_FROZEN };

typedef struct {
  uint32_t gen, end_id, last_id, tail_first_id, tail_end_id, last_tail_id;
  bool use_tail, in_tail, started, tail_started;
  bool partial;  // the GOP moved on (a new IDR) or the tail dropped AUs before they were read: the end is missing
  size_t size;   // config + every AU in the stream when it began (squeezed AUs make the real stream shorter)
  size_t largest;
  int aus;       // AUs read so far
} gop_read;

// GOP_READ_NONE: nothing decodable yet (no IDR or no SPS/PPS); GOP_READ_FROZEN: the GOP is full and its tail lost
// AUs (or never started), so nothing decodes to now.
int gop_read_begin(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed);
// The next AU (into the arena: copy it before the lock goes), NULL at the end or when the rest is gone (partial).
// AUs longer than cap end the stream as partial.
const uint8_t *gop_read_next(gop_read *r, const gop_buf *gop, const gop_buf *tail, bool tail_live, size_t cap,
                             size_t *len);

#ifdef __cplusplus
}
#endif
