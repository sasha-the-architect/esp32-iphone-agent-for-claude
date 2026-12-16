// Mirrored H.264 from AirPlay to BLE: keeps the current GOP in PSRAM and sends it on `snap`,
// or every access unit while `stream on`. Also runs `bench` and computes the video stats.
#pragma once
#include <Arduino.h>
#include "src/video/gop_read.h"
#include "src/video/live_batch.h"

bool video_begin();
void video_on_config(const uint8_t *sps_pps, size_t len);  // AirPlay callbacks (mirror task)
void video_on_au(const uint8_t *au, size_t len, bool idr);
void video_on_lost();  // AirPlay dropped a video packet for good (status "lost")
void video_stream(bool on, char who);             // who: FROM_APP or FROM_CLI (ble_link.h); one is sent at a time, the app first
// The CLI's `stream on at <ts>` (after video_stream(true, FROM_CLI)): its decoder is in step up to the AU stamped ts
// (0: none yet). Its session goes on right after it, in the GOP or the tail past a full GOP; and as it takes VF_RESUME,
// a failed send is retried from that AU instead of starting over from the IDR (docs/cli-protocol.md).
void video_cli_resume(uint32_t ts);
void video_snap(const String &id, char who);      // replies "<id> ok" when the GOP is sent, to who
void video_bench(const String &id, uint32_t kb, char who);  // replies "<id> ok <ms>"

struct VideoStats {
  uint32_t kbps, idr_ms, gop_bytes;
  uint32_t age_ms;  // since the last frame from AirPlay (0: none yet); grows on a still screen too
  float fps;
  uint32_t overflows;  // times the GOP filled up since boot
  bool frozen;         // GOP full and who's stream not going on from it: no new frame until the next IDR (#25)
  uint32_t lost;       // video packets dropped for good since boot: the picture may not decode until an IDR
};
VideoStats video_stats(char who);  // frozen is as seen by who's stream
String video_debug();              // `vdbg`: the tail and the app stream's state, for a frozen screen

// The fleet link's `snap` (fleet_link.cpp, docs/fleet-server.md): the stored video as one Annex-B H.264 stream that
// decodes to the screen now (src/video/gop_read.h), read a piece at a time while it uploads; the AirPlay task goes
// on adding AUs meanwhile. No AU-sized buffer: each piece is copied from the stored video under its lock (AirPlay
// closes the mirroring when it cannot get PSRAM for a packet).
struct VideoUpload {
  gop_read r;
  uint8_t cfg[GOP_CFG_MAX];
  size_t cfgLen, cfgPos;
  gop_read_au au;  // the AU being sent, and how much of it went
  bool haveAu;
  size_t auPos;
  size_t size;  // the stream's length when it began; read() pads with zeros (H.264 trailing_zero_8bits)
  size_t done;  // bytes read() gave so far
};
bool video_upload_begin(VideoUpload &u, String &err);  // false: no picture to send (err says why)
size_t video_upload_read(VideoUpload &u, uint8_t *dst, size_t n);
void video_upload_end(VideoUpload &u);

// The fleet link's live feed (fleet_link.cpp): batches of frames, planned then read out a piece at a time
// (src/video/live_batch.h).
typedef live_batch VideoLive;
// Plans the next batch of at most cap bytes: its length, 0 when there is nothing new (why set when there is no
// stream at all: no mirroring, frames lost).
size_t video_live_plan(VideoLive &l, size_t cap, String &why);
size_t video_live_read(VideoLive &l, uint8_t *dst, size_t n);  // the planned batch's bytes, in order

// Running totals for the periodic `diag` lines (diag.cpp): it logs the change over each window.
struct VideoDiag {
  uint32_t aus, bytes, idrs;  // from AirPlay
  uint32_t maxGapMs;          // the longest wait between two AUs (or since the last one) since the last call
  uint32_t sinceIdrMs;        // 0: no IDR yet
  int gopAus;
  uint32_t gopKb, overflows, frozenMs;
  int gopUnref;                  // AUs a squeeze would drop (unreferenced, not the newest)
  uint32_t gopUnrefKb, squeezes;  // frozenMs: how long the GOP has been full (0: it isn't)
  bool frozen;                          // as the app's stream sees it (status fz)
  uint32_t wifiChunks, wifiFails, bleChunks, bleFails, flips;  // the app's chunks by link, and link switches
  uint32_t resyncs, resumes, resumeMisses, tailBreaks;
  bool following;  // the app's stream goes on AU after AU in this GOP (or its tail)
  char lastWhy;    // why it last stopped following (vdbg `uf`: w r n c g t b, '-' never)
};
VideoDiag video_diag();
