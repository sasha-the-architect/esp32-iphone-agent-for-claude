# Brief for the agent working in Xcode

You are working on the iOS app in `ios/` of this repository, branch `claude/sleepy-babbage-5qzz1q`. Another Claude
session (in the cloud, with no Mac) wrote the fleet features and builds the dashboard they talk to. It cannot compile
Swift. You can. Work in two parts, in this order, and push to this same branch after each.

Background, in three lines: this is our fork of ESP32 iPhone Agent (MIT, Henry Yuan; keep the credit, see
`AGENTS.md`). The app runs saved "intents" on an iPhone, driving it through an ESP32 board. We run a private fleet
of phones from our own dashboard (a FastAPI service, repository `sasha-the-architect/tiktok-dashboard-railway`).
Read `ios/FLEET.md` first.

## Part A: make it build and run (do this first)

The last app commits on this branch were written without a compiler:
`App: fleet build switch, dashboard link, model settings from the dashboard` and the one after it. New files:
`IPhoneAgent/Services/FleetBuild.swift`, `Services/FleetLink.swift`, `UI/FleetSection.swift`,
`IPhoneAgentTests/FleetTests.swift`; changed: `Services/Settings.swift` (`applyExternalModel`),
`Services/RemoteLog.swift`, `Board/BoardCommands.swift` (the `r` reason code), `App/RunSession.swift`,
`Agent/AgentLoop.swift`, `App/AppModel.swift`, `App/IPhoneAgentApp.swift`, `App/AppUpdate.swift`,
`App/FirmwareUpdater.swift`, `Board/Firmware.swift`, `UI/SettingsView.swift`, `project.yml`, `Info.plist`,
`Config/*.xcconfig`.

1. `cd ios && xcodegen` (the project file is generated from `project.yml`; never hand-edit the `.xcodeproj`).
   `Config/Local.xcconfig` is git-ignored and holds the owner's team and bundle ID: do not commit it.
2. Build the `IPhoneAgent` scheme. Fix every compile error with the smallest change that keeps the intent of the
   code (the commit messages and `ios/FLEET.md` say what each piece is for). Do not redesign.
3. Run the unit tests (`ios/scripts/test.sh`, or the test action in Xcode) and fix what the fleet changes broke.
   `FleetTests.swift` must pass. Leave unrelated failing tests alone and list them.
4. Install on the connected iPhone and check by hand: the app launches; Settings shows a Fleet section; opening
   `iphoneagent://enroll?url=https%3A%2F%2Ftiktok-dashboard-railway-production.up.railway.app&token=flt_test_0123456789abcdef`
   (paste it into Safari) shows the "Link this iPhone to …?" confirmation and Cancel leaves nothing linked.
5. Commit with a message that lists what you had to change and why, and push to this branch.

Things the reviewing agent could not settle by reading, so look at them: two `.alert` modifiers on the root view in
`App/IPhoneAgentApp.swift` (do both show on iOS 16?); actor isolation of the `busy` closure in `App/AppModel.swift`;
`FleetLink.refreshBeforeRun` must never delay a run by more than 2 seconds.

## Part B: let the dashboard see and steer the phone through the app

Why: the board's link is the weak point. With TikTok playing, the phone's mirroring video to the board stalls for up
to a minute, so a picture of the screen taken through the board goes stale, and the dashboard can only start saved
intents. The app already holds the current decoded screen and can run a task from text. So the app should hand both
to the dashboard directly, over the phone's own network.

The phone is linked to the dashboard by `FleetLink` (base URL in defaults, token in the Keychain; all requests send
`Authorization: Bearer <token>`). The dashboard side below is being built by the cloud session; code against it
exactly and tell the owner if something in it cannot work on iOS.

1. **A work poll.** While linked, and while the app is in the foreground or connected to its board, keep one request
   open: `POST <base>/api/v1/app/next` with JSON `{"wait": 25, "busy": <a run is going>, "app": "<version (build)>"}`.
   The server answers within about 25 seconds with `{"work": null}` or one item:
   - `{"work": {"id": "ab12cd34", "kind": "screen"}}`
   - `{"work": {"id": "ab12cd34", "kind": "task", "prompt": "...", "timeout_s": 300}}`
   - `{"work": {"id": "ab12cd34", "kind": "stop"}}` (stop the run in progress)
   Ask again at once after an answer; after a failure back off (2 s doubling to 60 s). No polling when not linked.
   Find out what iOS allows here in the background (the app keeps running while it is the board's BLE central: the
   existing remote debug log already polls during a run) and say in your commit message what you observed.
2. **Screen.** For `kind: "screen"`: take the newest decoded frame the app has (the one a run would look at; find
   where `RunSession`/the video pipeline keeps it), encode JPEG (quality about 0.7, full size) and
   `POST <base>/api/v1/app/screen` with headers `Content-Type: image/jpeg`, `X-Request-Id: <id>`,
   `X-Frame-Age-Ms: <how old that frame is>`. If there is no frame, POST an empty body with
   `X-Why: <short reason>` (mirroring off, no board).
3. **Task.** For `kind: "task"`: start a run with that prompt exactly as if the user had typed it in the chat (find
   the function the chat's send button and the Debug `iphoneagent://run` path use; reuse it, do not copy it). If a
   run is already going, answer at once with the result below and `"status": "busy"`. When the run ends,
   `POST <base>/api/v1/app/task-result` with JSON
   `{"id": "<id>", "status": "ok" | "failed" | "stopped" | "busy", "answer": "<the run's answer text, up to 4000
   chars>", "reason": "<StopWatchUI.reasonCode value>", "steps": <int>, "seconds": <int>}`.
   A task from the dashboard must respect the same consent and safety prompts a typed task does.
4. **Settings › Fleet** shows a line for the work poll: "Connected to the dashboard" / the last error.
5. Never log the token; keep every new networking type testable (decode/encode of the three payloads in
   `FleetTests.swift`).

### The dashboard's side is live (added after it was built and tested)

Base URL `https://tiktok-dashboard-railway-production.up.railway.app`. Exact behaviour:
- `POST /api/v1/app/next` → `{"work": null}` or `{"work": {"id", "kind": "screen" | "task" | "stop", "prompt"?,
  "timeout_s"?}}`. 401 for a wrong token, 429 when asked too fast.
- `POST /api/v1/app/screen`: `X-Request-Id` and a numeric `X-Frame-Age-Ms` are required with a picture (400
  without). An empty body needs `X-Why` (400 without). Not a JPEG: 400. Over 3 MB: 413. Unknown id: 404. Answers
  `{"status": "stored", ...}` or `{"status": "no_picture", "why"}`.
- `POST /api/v1/app/task-result` → `{"status": "recorded", "id"}`; 404 for an unknown id.
- `stop` needs no answer from the app.
To try it without the dashboard's pages: the owner's cloud session can queue a screen request or a task for the
phone and read the result.

## How to hand back

Push to this branch. In the commit message (or a short note in the pull request if one exists) say: what compiled
first time and what did not, what you changed, what you tested on the phone and what you could not, and anything in
this brief that turned out to be wrong.
