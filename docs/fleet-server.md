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
- sends `ui <json>` lines with the run's state (idle every 5 s; mood, phase, step, `f` finished) and `answer <text>`
  after a run;
- runs pick `i` when the board sends the unprompted line `btn run <i>`, and stops a run on `btn stop`.

The board matches a command's intent name against the picks (exact, then ignoring ASCII case), sends `btn run <i>`,
follows the run through the `ui` lines and reports to the server.

Code: `hardware/hid_bridge/src/fleet/fleet.c` (the state machine, pure C, host tested in
`hardware/tests/test_fleet.c`) and `hardware/hid_bridge/fleet_link.cpp` (HTTPS, settings, Bluetooth hooks).

## Limits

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
  the upstream release. Update it over USB (`hardware/flash.sh`).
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
| every 15 s (5 s while a command runs), and right after a change | `POST /api/v1/esp32/heartbeat` | `{"status":"online","display_name","model","fw","fleet_link":"1","transport":"wifi","ip","fleet":{...}}`; response `{"cancel":true}` stops the running command |
| every 3 s while ready | `GET /api/v1/esp32/fleet/commands?limit=1` | `{"commands":[{"id","command_type","payload",...}]}`; the server marks the command claimed |
| on start, on help, at the end | `POST /api/v1/esp32/fleet/commands/{id}/ack` | `{"status":"running"\|"success"\|"failed","result":{...},"error"?}` |

`fleet` in the heartbeat:
```json
{"ready":true,"app":1,"hid":1,"why":"","intents":["Morning feed","Post draft"],
 "run":{"command_id":"…","state":"waiting|starting|running|finishing","intent":"Post draft","intents":[…]}}
```

Commands:

| `command_type` | `payload` | What the board does |
|---|---|---|
| `run_intent` | `{"name":"Post draft","timeout_s":900}` | runs one saved intent |
| `run_intents` | `{"names":["A","B"],"stop_on_failure":true,"timeout_s":900}` | runs them in order (3 s apart, each once the app is idle again); after a failure the rest are skipped unless `stop_on_failure` is false |
| `stop` | `{}` | sends `btn stop` if the phone runs something |

Anything else is acked `failed` ("unsupported command_type"). `timeout_s` is per intent (10 to 3600, default 900);
at the limit the board sends `btn stop` and the intent fails.

Result:
```json
{"intents":[{"name":"Post draft","status":"ok","seconds":37,"help":false}],
 "answer":"Draft posted","error":"<first failure, if any>"}
```
Item `status`: `pending`, `running`, `ok`, `failed`, `skipped`. `help` is true when the run asked for someone at the
phone (a code, a payment confirm); the run keeps waiting until it is answered or times out.

The board only asks for a command when it is ready (the app linked and sending its state, the pointer paired, the
picks known, nothing running), so commands wait on the server while it is not. A board that goes away mid-command
stops sending heartbeats; the server should fail commands it has not heard about for a while.

## Tests

```sh
make -C hardware/tests test   # includes the fleet tests (needs mbedtls 3 and cJSON: apt libmbedtls-dev libcjson-dev)
make -C hardware/tests fleet  # the fleet tests alone
```
