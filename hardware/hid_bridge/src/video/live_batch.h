// The live feed's batches (the fleet link, video_link.cpp): every AU since the last batch, as frames
//   [u32 LE length][u8 flags][u32 LE timestamp][data]   flags: LIVE_CONFIG (SPS/PPS), LIVE_IDR
// The first batch, and the first after a new IDR, start with the config and the whole GOP (a catch-up, in batches).
// A batch is planned (which AUs, so its length is known), then read out a piece at a time: no batch buffer. Plain C
// on the caller's GOP and tail, called under the caller's video lock (live_plan) or copying through it (live_read's
// copy), so it can be unit-tested on the host.
#pragma once
#include "gop_read.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LIVE_CONFIG = 1, LIVE_IDR = 2, LIVE_HDR = 9, LIVE_MAX_AUS = 256 };
// live_plan's state when it planned nothing: no stream yet (no IDR, no SPS/PPS), or the stored video lost frames.
enum { LIVE_OK, LIVE_NONE, LIVE_LOST };

typedef struct {
  gop_read r;
  bool begun;   // r is on a GOP; false: the next batch starts over (config, then the GOP since its IDR)
  bool start;   // the planned batch begins a new stream (the server drops what came before it)
  bool broken;  // an AU of the batch went before it was read (zeros sent): the next batch starts over
  uint8_t cfg[GOP_CFG_MAX];
  size_t cfg_len;
  uint32_t cfg_ts;
  bool with_cfg;
  gop_read_au plan[LIVE_MAX_AUS];
  int n;
  int item;  // reading: the frame (-1 the config) and the bytes of it already read
  size_t pos;
} live_batch;

// Plans the next batch of at most cap bytes (under the video lock): its length; 0 when there is nothing new, with
// *state LIVE_NONE or LIVE_LOST when there is no stream at all.
size_t live_plan(live_batch *l, const gop_buf *gop, const gop_buf *tail, bool tail_live, bool tail_trimmed, size_t cap,
                 int *state);
// Copies n bytes of an AU from off (the caller takes its lock around gop_read_copy); false when it is gone.
typedef bool (*live_copy_fn)(void *ctx, const gop_read_au *au, size_t off, uint8_t *dst, size_t n);
// The planned batch's next n bytes, in order.
size_t live_read(live_batch *l, uint8_t *dst, size_t n, live_copy_fn copy, void *ctx);

#ifdef __cplusplus
}
#endif
