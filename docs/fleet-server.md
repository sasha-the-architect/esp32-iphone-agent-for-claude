# Fleet link: run saved intents from a dashboard server

This fork adds a **fleet link** to the default board image (USB+BLE HID). With it, a board polls a dashboard server
over the home Wi-Fi, takes the commands queued for it, and has the iOS app on its iPhone run the phone's saved
intents. Results (success or failure per intent, how long it took, the app's answer) go back to the server.

Based on [ESP32 iPhone Agent](https://github.com/onehumanbeing/esp32-iphone-agent) by Henry Yuan (MIT).

## How it works

```
dashboard ──HTTPS (board polls)──▶ ESP32-S3 board ──BLE `btn run <i>`──▶ iOS app ──runs the saved intent──▶ iPhone
          ◀──heartbeat, acks──────                ◀──BLE `ui` / `picks` / `answer`──
```

The board does not replay intents itself: replay needs the screen, a vision model and the app's checks (each step is
compared with its recorded screen before it is done). The app already lets a board start a saved intent: the
StopWatch's quick intents (docs/ble-protocol.md, "StopWatch quick intents"). So, with a server set and the board in
Bluetooth input mode, the board says `"board":"stopwatch","ui":1` in its status, and the stock app (App Store or
TestFlight, no changes) then:

- sends `picks ["name", ...]`: its **5 newest** saved intents (names cut to 24 bytes), when they change and every 3
  minutes;
- sends `ui <json>` lines with the run's state (idle every 5 s; mood, phase, step, text, `f` finished) and
  `answer <text>` after a run;
- sends `log <line>` for every (redacted) line of its debug log;
- runs pick `i` when the board sends the unprompted line `btn run <i>`, and stops a run on `btn stop`.

The board matches a command's intent name against the picks (exact, then ignoring ASCII case), sends `btn run <i>`,
follows the run through the `ui` lines and reports to the server.

Code: `hardware/hid_bridge/src/fleet/fleet.c` (the state machine, pure C, host tested in
`hardware/tests/test_fleet.c`) and `hardware/hid_bridge/fleet_link.cpp` (HTTPS, settings, Bluetooth hooks).

## Limits

- **AirPlay audio is on** unless someone turns it off (`apaudio off`, below "Since v14"; `flash.sh --no-audio` builds
  an image that starts with it off). With audio on, iOS sends the phone's sound to the board and TikTok shows its
  "AirPlay · Tap for more devices" casting bar and plays videos one after another, which derails intents. A
  `--no-audio` build looked like the fix, but an iPhone 15 Pro (iOS 26) set up mirroring to it, sent the codec settings
  and then no frame, and closed it after a minute (2026-12-14). That build still claimed audio in places, so the result
  is weak evidence; `apaudio off` is the consistent version to test again. **Do not send the sound back with "iPhone Speaker" in TikTok's device list**: iOS
  then ends Screen Mirroring (the click guard, below, is there for that tap).

- **Only the app's 5 newest saved intents can be run**, by name. Keep the ones the dashboard runs among the newest
  (re-save or duplicate an intent to bring it to the top); two picks with the same 24-byte name are refused.
- **Bluetooth input mode only.** In USB input mode a board that names itself gets no `hid` field in its status and
  the app will not run anything; the fleet link stays off there and the board is stock.
- **A home Wi-Fi with internet.** The board's own hotspot has none. Put the board on the home network from the app's
  board network settings (LAN mode, docs/ble-protocol.md "LAN mode"); the iPhone mirrors over the same network.
- **The app has to be running** (foreground, or background with its Bluetooth link up) with an AI model set up,
  Screen Mirroring on and a calibrated pointer. If it is not, a run fails with the reason ("the app did not start
  it ...", "the app stopped sending updates ...").
- **No firmware updates from the app.** This fork never reports `"ota":1`, so the app never offers to replace it with
  the upstream release. Update it from the dashboard (`ota`, below) once it runs fleet link v5; before that, over
  USB (`hardware/flash.sh`).
- **The board's StopWatch identity is a protocol reuse**, not a supported upstream feature: a future app release may
  change those lines. The host tests pin the format this fork speaks.

## Setup

1. Flash this fork's default image: `hardware/flash.sh` (or `--build-only` and flash the `.bin` yourself).
2. In the iOS app: Settings › Board › Input › **Bluetooth**, and put the board on your home Wi-Fi from the app's board
   network settings (LAN mode). Pair the Bluetooth pointer when the app asks.
3. On the dashboard, give the board a device key: Railway variable `ESP32_DEVICE_KEYS` = `{"<device_id>": "<key>"}`
   (the device id is what the dashboard will call the board).
4. Tell the board where the server is, over USB serial (any baud except 1200; `screen /dev/ttyACM0 115200`, or the
   Arduino serial monitor with newline endings):

   ```
   1 fleet {"url":"https://dashboard.example.com","key":"<the key from step 3>"}
   ```

   An optional `"name"` (1-16 letters, digits and spaces, e.g. `"Fleet 02"`) is what the board shows in the iPhone's
   Bluetooth and Screen Mirroring lists; it is kept across firmware updates and the board restarts to take it. The
   dashboard's **Add a board** makes the whole line (and the device key) and the setup kit sends it.

   `1 fleet` shows the settings (the key only as `set`), whether the link is on and what it did last;
   `1 fleet off` forgets them. The same command works from the app's link or a paired `esp32agent` computer.
5. On the iPhone: **AssistiveTouch on** (the pointer) and **Full Keyboard Access off** (Settings › Accessibility ›
   Keyboards & Typing). Full Keyboard Access takes Space ("Activate") and Tab ("next item") for itself: the board's
   `type hello world` comes out "helloworld" and `key tab` does nothing, while letters and Enter go through and the
   board answers `ok` (iPhone 12 Pro, 2026-12-07). Reassigning only Space leaves its other keys taken: turn it off.
6. Within a few seconds the board's heartbeat reaches the dashboard: the device lists the phone's quick intents and
   says whether it is ready (and why not).

## Server API (what the board calls)

All requests carry `X-Device-Key: <key>`. Over HTTPS the board checks the server against the Mozilla roots built into
the ESP32 core; the TLS buffers live in PSRAM (fleet_link.cpp, `fleetCalloc`).

| When | Request | Body / response |
|---|---|---|
| every 15 s (5 s while a command runs), and right after a change | `POST /api/v1/esp32/heartbeat` | `{"status":"online","display_name","model","fw","build","fleet_link":"14","transport":"wifi","ip","mirror","vage","up","health":{...},"fleet":{...}}` (`mirror`: Screen Mirroring `off`, `connected` or `on`; `vage`: ms since the last frame; `up`: s since boot; `build`: the first 8 hex digits of the running image's ELF SHA-256, all ESP-IDF keeps in RAM; the dashboard matches them against the image); response `{"cancel":true}` stops the running command |
| every 3 s while ready | `GET /api/v1/esp32/fleet/commands?limit=1` | `{"commands":[{"id","command_type","payload",...}]}`; the server marks the command claimed |
| every 3 s while not ready (no app) | `…&types=board,snap,ota` | the console, the screen and updates still work without the app |
| every 3 s while an intent runs | `…&types=snap` | the screen, to watch the run |
| for an `ota` | `GET /api/v1/esp32/firmware/{image_id}.bin` | the image, checked against the command's `size` and `sha256` |
| while a page watches (the poll's `"live":true`; the dashboard answers false while the board's heartbeat says `mirror` off) | `POST /api/v1/esp32/fleet/live` | the live feed (below); answer `{"live":bool,"restart":bool}` |
| for a `snap` | `POST /api/v1/esp32/fleet/commands/{id}/snap` | the stored video, `Content-Type: video/h264`, `Content-Length` (see `snap` below); the server finishes the command |
| on start, on help, at the end | `POST /api/v1/esp32/fleet/commands/{id}/ack` | `{"status":"running"\|"success"\|"failed","result":{...},"error"?}` |

The board keeps one connection open between requests. Since fleet link v12, a heartbeat, poll, live batch or ack
that times out or loses the connection on a reused connection is sent once more on a new connection (each may reach
the server twice; an ack repeated is taken as the same one); a `snap` upload is not. Small requests wait 6 s for
an answer, the poll 10 s (a poll answered later than 6 s has claimed its command, and a retry would leave it claimed
but never run). Each retry is in the log: `fleet: <error> on a kept-alive connection, sending again on a new one`.

Since v12 the board also logs every change of Screen Mirroring, `fleet: mirror: off|connected|on` (the heartbeat's
`mirror`), and sends a heartbeat at once after it. The dashboard's link report (`app/stability.py`) reads the
stretches without video from these lines.

Since v13 the board gives the app time between runs. Right after a run the app says it is idle before it takes a new
one (it still wraps up, and its `ui` lines may stop for a moment), and a `btn run` sent then was let go (PB5
2026-12-22: the second of three intents failed "the app did not start it"). So between two intents of a series, and
for a first intent within 20 s of the last command's end, `btn run` waits until the app has been linked, sending its
state and running nothing for 20 s without a break (still at most 60 s in all, as before: then "the phone stayed busy
with another task" or "the iOS app sends no run state"). And a `btn run` the app has not taken 15 s later, with the
app idle, is sent once more; the intent still fails 30 s after the first press. A run that started is never pressed
again. Between two intents of a series the board can now take up to about 90 s (the dashboard's overrun allowance
counts 95 s per intent).

Since v15 the board notices the end of a run whose finish line was lost. The app sends that line once and then only
says it is idle; a board that missed it stayed "busy with a command" until the intent's limit and reported `timed out`
(PB5 2026-12-21: ten minutes, for a run that was done). Now a running intent also ends when the app has said it is idle
for 8 s without a break, in practice 10 to 15 s after the run ended: `ok` when the app sent an answer for it (it does
so only for a run that was done), else `failed` with "the app went idle without reporting how the run ended", `reason`
`other`. That failure can be a run that was done but had no answer, one that failed, or one stopped on the phone.
`seconds` then counts to the app's first idle line.
An app that goes quiet (no `ui` line for 15 s) after its answer ends the intent `ok` too; without an answer it is
`failed` with "the app stopped sending updates ...", as before. And once an answer is there the intent's limit waits up
to 20 s for the app to say it is idle, so a run done just before its limit is not reported `timed out`.

### Since v14: the click guard, `apaudio`, what a session was

All three commands work from the dashboard's console (`board` lines), the app's link, a paired computer and USB serial.

| Command | What it does |
|---|---|
| `guard` | the click guard's mode: `ok off`, `ok log` or `ok on` |
| `guard off\|log\|on` | sets it, at once, and keeps it across restarts and updates. Default `log` |
| `apaudio` | AirPlay audio: `ok on` or `ok off`; `(now on: restart the board to apply)` when the stored setting is not this boot's |
| `apaudio on\|off` | stores it for the next boot. Default `on` |
| `reboot` | answers `ok restarting`, then restarts the board. From the dashboard it waits until the command's result is in (at most 20 s), so make it the last line. Screen Mirroring ends: someone has to start it again on the iPhone |

**The click guard.** TikTok's "AirPlay" bar opens the list of AirPlay devices, and a tap on its "iPhone Speaker" row
makes iOS end the whole mirroring session: all three losses during runs on PB5 (2026-12-21/22) followed a tap at
height 0.735. The app logs where a tap goes before it sends the click, and relays its log to the board, which does the
clicking. A line of that log arms the guard for 5 s when it

- contains `iPhone Speaker` (any case), or
- is a tap aimed at a height from 0.725 to 0.745 of the screen: `tap (0.388, 0.735): pointer from …`, or the step
  before it, in thousandths of the screen: `step: tap "…" -> at(x: 388, y: 735)`, or
- is the app's `tap again: …` after such a tap, with the pointer still there: a new 5 s from that line. The app presses
  once more when a tap changed nothing, as a blocked one always looks, and that came 18 s after the tap once.

Two lines with the name arm nothing, because no tap of the row follows them: `step 204: tap text="iPhone Speaker" …`,
the record of a step that is over, and a `step: tap "iPhone Speaker" -> …` that is not `at(x: …, y: …)` (the row was
not found, so the app taps nothing).

The next tap aimed elsewhere disarms it (a tap line at the very place an "iPhone Speaker" step named is that step's
tap, at any height), and so does a long press or a drag. So does the pointer leaving the place: `home`, or moves (or
`abs`) that add up to more than 20 pointer units by the next press. That covers the next tap when its own line was
dropped; the app's `move 12 0` and back, with which it finds its pointer, changes nothing. While it is armed **and an intent of the dashboard runs**, a
`click` or `press` from the app is held back in mode `on` (the app is told `ok`, as if it had happened: an error would
fail its step), or done and logged in mode `log`. A `release` always goes through. Clicks from the dashboard's console
and routines, a paired computer or USB serial are never touched, nor is anything outside a run.

```
guard: would block click (tap at 388 735 of 1000)     mode log: the click was done
guard: blocked press (speaker row by name)            mode on: it was not
```

Start in `log` and compare its lines with the app's taps over several runs: a loss of mirroring after a tap at 0.735
*without* a line means the app's log line never arrived (the relay is best effort: 10 lines a second, dropped while the
link is busy). A line on a tap or swipe that was fine is a false alarm: any tap at that height counts, whatever is
there, and so does a swipe that starts within 5 s where such a tap was. The guard does not close the device list and does not remove the bar.

**`apaudio off`.** The board stops saying that it takes sound, everywhere: the audio bits of its features (9, 10, 11,
18-21 and 30) are clear in the Bonjour record and in `GET /info`, `_raop._tcp` is not advertised, and `/info` has no
`initialVolume`, `audioLatencies`, `audioFormats` or `txtRAOP`. An audio stream that is set up anyway is answered as
before and logged (`setup: an audio stream although apaudio is off`). With `on` every answer is byte for byte what v13
gave (hardware/tests/test_airplay.c). Whether iOS still mirrors to such a board, and whether TikTok's bar goes, only
the test below can say.

1. With nothing queued, note how long the bar takes to show with audio on.
2. On the dashboard's console: `apaudio off`, then `reboot` (not a power cycle: `reboot` first takes the board's
   Bonjour records back, which the iPhone would otherwise remember for over an hour, `_raop._tcp` among them). When the
   board is back, `apaudio` answers `ok off`, and its log has `airplay: audio off` from the boot. Then turn the iPhone's
   Wi-Fi off and on, in case it missed that.
3. On the iPhone, start Screen Mirroring to the board and open TikTok within 30 s, with the sound up.
4. Watch the phone itself for 5 minutes. Do it all at least twice.
5. "No bar" counts only when, the whole time, the phone shows Screen Mirroring active, the board's session is open
   (heartbeat `mirror` `on`, no `session: ended` line, and frames still coming), and TikTok is audibly playing from the
   phone. Without all three it says nothing: a session that iOS gave up shows no bar either.
6. Bar still there: check that the log has no `setup: audio stream`, restart the iPhone (it may remember the board) and
   try once more. No picture, or closed after a minute: `apaudio on`, `reboot`.

**What a session was.** A few lines in the board's log (`logs`, and the app's log as `board: …`):

```
setup: sender AirPlay/960.7.2, sourceVersion 960.7.2, osVersion 27.0     "-": the phone did not say
setup: session from iPhone16,1, timing port 51125                       the phone's name is no longer logged
setup: mirror stream on port 7100, type 110
setup: audio stream ct=8 spf=480 sr=44100 type=96 audioFormat=16777216 usingScreen=1
mirror: codec packet, option 16 01, 36 bytes                            option 56 (or 5e): "(paused)", no video follows
teardown (audio) after 254 s, 5120 video frames, audio was set up
teardown (session) after 255 s, 5123 video frames, audio was set up
session: ended (teardown) after 255 s, 5123 video frames, audio was set up
```

`audioFormat`, `usingScreen` and `isMedia` are there only when the phone sends them; `ct` 8 is the screen's sound
(AAC-ELD), 2 a player's (ALAC). `teardown` names the streams the phone ends (`audio`, `video`, or `session` when it
names none: everything). `session: ended` comes once per session: `teardown` (the phone ended it), `connection closed`
(it went without saying so), `a new setup`, or `another session took over`. Video frames are the packets received since
the session's setup: 0 with a session of a minute is what the 2026-12-14 build saw.

`fleet` in the heartbeat:
```json
{"ready":true,"app":1,"hid":1,"why":"","intents":["Morning feed","Post draft"],
 "run":{"command_id":"…","state":"waiting|starting|running|finishing","intent":"Post draft",
        "step":4,"limit":20,"phase":"running","text":"Opening the drafts","w":"mirror","intents":[…]}}
```
While an intent runs (`state` `running`), `run` says where the app is, from its last `ui` line (fleet link v11):
`step` and `limit` (the step it is on, the most it may take), `phase` (`running`, `help`, `countdown`, `recording`,
`paused`, `resuming`, `standby`), `text` (what the app shows, at most 80 bytes, left out when empty) and `w` only
while the run is paused on a link the user has to fix (`mirror`, `locked`, `hid`). `run.intents` are the result's
items so far (below).

`health` in the heartbeat (fleet link v11), the board's own numbers, as its `status` says them:
```json
{"heap":31240,"blk":18420,"psram":2981200,"rst":"power-on","rssi":-58,"ch":6,"lost":0,"ovf":0,"fz":0,"fps":14.8,
 "kbps":820,"vage":140,"drop":0,"rdrop":0,"ble_dbm":0,"wifi_dbm":15,"note":"online, ready"}
```
`heap` / `blk`: free internal RAM and its largest free block (bytes); `psram`: free PSRAM; `rst`: why the board last
restarted (`power-on`, `brownout`, `watchdog`, `crash`, `software`, `usb`, `other`); `rssi` / `ch`: the home
network's signal (dBm, 0 unknown) and channel; `lost`: video packets dropped for good since boot; `ovf`: times the
stored video filled up; `fz`: 1 while it is full and frozen; `fps`, `kbps`, `vage`: the mirroring video now (`vage` ms
since the last frame); `drop` / `rdrop`: video notifies and replies dropped on the app's Bluetooth link since boot;
`ble_dbm` / `wifi_dbm`: the `radio` settings; `note`: what the link did last (`fleet`'s `link`). The board's `diag`
console line (a `board` command) gives the last 5 s window of its radio and video counters on one line.

Commands:

| `command_type` | `payload` | What the board does |
|---|---|---|
| `run_intent` | `{"name":"Post draft","timeout_s":900}` | runs one saved intent |
| `run_intents` | `{"names":["A","B"],"stop_on_failure":true,"timeout_s":900}` | runs them in order (each once the app is idle again: since fleet link v13, idle without a break for 20 s); after a failure the rest are skipped unless `stop_on_failure` is false |
| `stop` | `{}` | sends `btn stop` if the phone runs something |
| `board` | `{"lines":["type hello","key enter"],"gap_ms":100}` | the dashboard's console: runs each line through the board's own command handler (as from the app), one at a time, and acks every reply (`{"replies":[{"line","reply"}]}`). At most 20 lines of 200 bytes; lines that could cut the board off (`fleet …`, `net …`, `hidmode`/`ptrmode …`, `unpair`, `ota`, `snap`/`bench`/`stream`) are refused. `wait MS` (at most 30000) pauses there without a board command: a routine's steps (the dashboard's Restart mirroring) |
| `snap` | `{}` | a picture of the screen: uploads the stored Screen Mirroring video (below) |
| `ota` | `{"image_id":3,"size":1775920,"sha256":"…"}` | a firmware update (below); taken only while nothing runs |

Anything else is acked `failed` ("unsupported command_type"). `timeout_s` is per intent (10 to 3600, default 900);
at the limit the board sends `btn stop` and the intent fails.

Result:
```json
{"intents":[{"name":"Post draft","status":"failed","seconds":37,"help":false,"step":7,"limit":20,
             "error":"Failed: the Post button never showed","reason":"goal_not_reached"}],
 "answer":"…","error":"<first failure, if any>","log":"<the app's log tail, failed runs only>"}
```
Item `status`: `pending`, `running`, `ok`, `failed`, `skipped`. `help` is true when the run asked for someone at the
phone (a code, a payment confirm); the run keeps waiting until it is answered or times out. Since fleet link v11:

- `step` / `limit`: the step the run reached and the most it could take (the app's `ui` `s` / `l`); left out when
  the app never said (the intent did not start).
- An item's `error` when the app ended the run as failed is **the app's own text** (the `ui` line's `t`, at most 80
  bytes: the failed step's words, or why the run could not start); only when that is empty, `the app reported the
  task failed`. The board's own reasons are as before (`timed out after N s`, `the app did not start it …`,
  `cancelled from the dashboard`, …).
- **A run stopped on the phone** (Stop in the app or the island, a cancelled start) ends `failed` with the error
  `stopped on the phone`. The app's finish line has mood `idle` for it (`success` for a done run, `failure` for a
  failed one); before v11 the board took it for a success.
- `reason` (an intent that did not end ok; an `ok` intent has none): why, as a short stable code of `[a-z_]`, next
  to the `error` text. For a dashboard to put in plain words and to count; the text stays for the detail.
  - The app's own, from its finish line (`ui` `r`; an app that sends none, or anything that is not a code, counts
    as none): `stopped`, `goal_not_reached`, `model_unreachable`, `model_refused` (key, quota, content filter),
    `screen_lost` (Screen Mirroring or the screen source), `pointer` (the board's mouse is not paired or not
    moving), `timeout` (a model request), `start_failed`, `other`.
  - The board's: `timeout` (the intent's `timeout_s`), `stopped` (stopped on the phone and the app sent no code),
    `not_offered` (the name is not among the app's quick intents), `cancelled` (from the dashboard: the running
    intent and those it never got to), `other` (everything else: a failed run without a code, the app did not start
    it, went quiet, or went idle without saying how the run ended (v15), its link dropped, the
    pointer is not connected, the phone stayed busy, two intents of one name).
  - An intent skipped after an earlier failure has no `reason` (the failed one before it has).
- `log` (failed runs only): the newest lines of the app's debug log during the command, one per line (`\n` after
  each). The board keeps the newest 2 KB of the app's `log` lines (each cut to 240 bytes) from the command's start
  to its last report and nothing otherwise; the result takes as many whole lines from the end as fit its 4 KB.

The board only takes intent commands when it is ready (the app linked and sending its state, the pointer paired, the
picks known, nothing running), so they wait on the server while it is not; `board` is taken whenever nothing runs, and
`snap` always. A board that goes away mid-command
stops sending heartbeats; the server should fail commands it has not heard about for a while.

### `snap`: the phone's screen

The board keeps the iPhone's Screen Mirroring video (H.264) since the latest keyframe, for the app (video_link.cpp).
For `snap` it uploads all of it as one Annex-B stream that decodes to the screen now: SPS/PPS, the keyframe, every
frame since, and past a full (frozen) GOP its tail (`src/video/gop_read.c`, host tested in
`hardware/tests/test_gop_read.c`). The server decodes every frame and keeps the last as the picture (the dashboard:
`app/screens.py`, PyAV). One AU at a time is copied out under the video lock into PSRAM, so AirPlay goes on meanwhile.

- Size: up to the 4 MB GOP plus a 2 MB tail; a still screen's GOP is small, a busy one fills in minutes. The
  `Content-Length` is the stream when the upload began; AUs squeezed out meanwhile (unreferenced P-frames) leave it
  short, and the board pads with zero bytes (H.264 trailing zeros, ignored by decoders).
- A new keyframe mid-upload ends the stream early (zero-padded): the picture is then the newest frame that made it.
- Refused, acked `failed` with the reason: no mirroring (`no video: start Screen Mirroring …`), no keyframe yet, or a
  full GOP whose tail lost frames (`… restart Screen Mirroring on the iPhone`).

### The live feed

Not a command: the command poll's answer carries `"live":true` while someone has the device page's live view open
and the board's last heartbeat did not say `mirror` off (with mirroring off the dashboard answers false).
The fleet task then sends what the video got since its last batch, every 250 ms (at once while catching up),
`POST /api/v1/esp32/fleet/live`, as frames `[u32 LE length][u8 flags][u32 LE timestamp][AU]` (flags 1: SPS/PPS,
2: IDR; video_link.h `video_live_fill`). A stream starts with SPS/PPS and the whole GOP since the last keyframe,
split into batches of at most 320 KB, the first marked `X-Live-Start: 1`; a new IDR starts a new stream. With nothing
to send it posts an empty batch with `X-Live-Why` every 2 s. Each answer's `live` keeps it on for 10 s; `restart`
starts the stream over (the server lost it). The reader follows the stored video by AU id
(`src/video/gop_read.c`, `gop_read_follow`, host tested): new AUs, a new GOP, the tail past a full GOP; AUs dropped
before they were read end the stream until the next IDR. No batch buffer: a batch is planned (which AUs, so its
length is known) and read out of the stored video a piece at a time as HTTPClient sends it
(`src/video/live_batch.c`, host tested; snap reads the same way). PSRAM is short while mirroring, and AirPlay closes
the mirroring when it cannot get room for a packet (`mirror: out of PSRAM`): fleet link v6's 320 KB batch buffer did
exactly that on the first hardware test (2026-12-09). `fleet` shows `live: on (PSRAM free …)`, `live: <reason>` and
`live failed: …` in its last note.

The dashboard relays the batches as they are (in memory, `app/live.py`) and the page decodes them with WebCodecs.

### `ota`: firmware updates from the dashboard

The fleet task downloads the image and hashes it; a writer task with its stack in internal RAM (flash writes turn the
PSRAM cache off, and the fleet task's stack is in PSRAM) makes the `Update` calls (ota.cpp, `ota_writer_*`), after
the same header check as an update from the app (`ota_image.h`: an 8 MB `ESPA:usb-8m` app). Only a complete image
whose SHA-256 matches is set to boot. The board then acks `running {"rebooting":true,"from_build":"…"}` and
restarts; the server marks the command done when the heartbeat reports the new `build`.

The new image keeps itself only once it reaches the dashboard: on a board with a server set it is confirmed at its
first good heartbeat, and if none gets through in 10 minutes it marks itself bad and reboots into the previous image
(the bootloader's rollback; a crash before that rolls back too). So a bad update can never leave a board that the
dashboard cannot update again. The previous image then heartbeats its old build, and the server fails the command
("rolled back"). Without a server set, the app's rule is unchanged (confirmed once the app links or after 30 s).

## Tests

```sh
make -C hardware/tests test   # includes the fleet tests (needs mbedtls 3 and cJSON: apt libmbedtls-dev libcjson-dev)
make -C hardware/tests fleet  # the fleet tests alone
make -C hardware/tests gopread  # the snap upload's video reader alone
make -C hardware/tests airplay  # GET /info with audio on and off, a session's log lines
```
