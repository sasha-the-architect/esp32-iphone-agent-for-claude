# Building the app for a fleet phone

Based on [ESP32 iPhone Agent](https://github.com/onehumanbeing/esp32-iphone-agent) by Henry Yuan (MIT, Copyright (c) 2026 Henry Yuan). Keep `LICENSE` and `NOTICE` in every copy, and credit the project in anything public built on it.

A fleet phone runs this app like any other phone. Two things differ:

- The build has `IA_FLEET_BUILD = YES`: the app does not look for its own update on the App Store and does not look for or offer board firmware (the dashboard updates the boards). Nothing else is hidden.
- The phone is linked to the dashboard by a QR code. From then on the dashboard sets the app's AI model and can read its text debug log.

Linking works in every build, also one without `IA_FLEET_BUILD`.

## 1. Settings for the build

```bash
cp ios/Config/Local.xcconfig.example ios/Config/Local.xcconfig
```

`Local.xcconfig` is git-ignored. Set:

```
DEVELOPMENT_TEAM = ABCDE12345          // your team ID (Xcode › Settings › Accounts)
IA_BUNDLE_ID = com.yourcompany.fleetagent   // your own, unique
IA_APP_NAME = Fleet Agent              // the name on the Home Screen
IA_FLEET_BUILD = YES

// Leave these empty (they are empty in Shared.xcconfig; do not set them):
// IA_TRIAL_ORIGIN =      no free line
// IA_POSTHOG_KEY =       no usage stats
// IA_PRESET_BASE_URL = , IA_PRESET_MODEL = , IA_PRESET_KEY =    the dashboard sets the model
```

Entitlements:

- Free Apple ID: set `IA_ENTITLEMENTS =` and `IA_WIDGET_ENTITLEMENTS =` (both empty). Hotspot Configuration needs a paid account; without it the phone joins the board's Wi-Fi with the password typed once.
- Paid account: keep the two lines from the example file.

## 2. Generate the project and open it

`ios/project.yml` is the source of truth; the Xcode project is generated from it with [XcodeGen](https://github.com/yonaskolb/XcodeGen).

```bash
brew install xcodegen      # once
cd ios && xcodegen
open IPhoneAgent.xcodeproj
```

Run `xcodegen` again after every pull that adds, removes or renames a source file, or changes `project.yml`.

## 3. Install

### With a free Apple ID (7 days)

1. Xcode › Settings › Accounts: sign in with the Apple ID. Its Personal Team ID goes into `DEVELOPMENT_TEAM`.
2. Connect the iPhone, pick it as the run destination, scheme `IPhoneAgent`, Run.
3. On the iPhone: Settings › General › VPN & Device Management: trust the developer. Settings › Privacy & Security › Developer Mode: on.

The install stops opening after 7 days: run it from Xcode again (the app's data stays). A free Apple ID signs only a few apps and devices at a time, so this is for a first phone, not for the fleet.

### With TestFlight (paid Apple Developer Program)

1. Create the app in App Store Connect with your `IA_BUNDLE_ID` (and the App ID `<IA_BUNDLE_ID>.activity` for the widget extension).
2. In Xcode: Product › Archive, then Distribute App › TestFlight Internal Only. Raise `CURRENT_PROJECT_VERSION` for each upload.
3. Add the fleet's Apple IDs as internal testers; each phone installs the app from the TestFlight app. A TestFlight build runs for 90 days.

An archive made in Xcode this way keeps `IA_STORE_BUILD = NO`. `fastlane beta` (see `fastlane/Fastfile`) also uploads to TestFlight, but it builds a store build (`IA_STORE_BUILD = YES`): that app asks on the phone before it sends anything to a model host it has not been allowed yet, so each time the dashboard moves the model to another host somebody has to tap Allow on every phone.

`fastlane`'s `check_no_preset` still refuses to upload a build that carries a model preset (`IA_PRESET_*`), and `fastlane` clears those values for its own builds. A fleet build needs none: the dashboard sets the model.

## 4. Link the phone to the dashboard

1. On the dashboard, open the phone's page: it shows a QR code for
   `iphoneagent://enroll?url=<dashboard base url>&token=<phone token>`.
2. Scan it with the iPhone's Camera and open the link.
3. The app asks: "Link this iPhone to <host>? The dashboard will set this app's AI model and can read its debug log." Tap Link.

The link is taken only if the address is `https`, has a host and no user name or password, and the token is 16 to 128 characters of `A-Z a-z 0-9 _ -`. Nothing is linked without the tap.

Settings › Fleet then shows the dashboard's host and when the settings were last fetched, with Fetch settings now and Unlink. Unlink forgets the dashboard and its token and turns the remote debug log off if it still points at that dashboard; the model settings stay as they are.

## 5. What the dashboard sets

- **The AI model.** The app asks `GET <base>/api/v1/app/config` (`Authorization: Bearer <phone token>`) when it is linked, when it starts, when it comes back to the front (at most once a minute) and just before a run (it waits at most 2 seconds, then runs with what it has). When the answer's `model` has a `version` the app has not applied yet, the app selects the provider Others and sets the base URL, the model, the planner and actor models, Extra body and the API key (no key in the answer removes the key). `"model": null` changes nothing. A run that is going keeps its model.
- **The remote debug log.** Its endpoint becomes `<base>/api/v1/applog` with the phone's token (Settings › Developer › Remote debug log, `docs/remote-debug-log.md`): the app uploads the end of its text log when the dashboard asks, with keys and tokens removed. Never screenshots.
- **Reports.** The app posts `{"kind": "enrolled" | "config_applied" | "config_error", "detail": "..."}` to `<base>/api/v1/app/report`. The same error is reported at most once in 10 minutes.

The token is kept in the iPhone's Keychain and the address in the app's preferences. Neither is part of the model setup the app keeps for a reinstall, and neither is written to the debug log.

## 6. What the board learns about a finished run

The `ui` line the app sends to a board with a screen (M5Stack StopWatch firmware) carries, on the line of a finished run, a short reason code `r` next to the text `t`:

`ok`, `stopped`, `goal_not_reached`, `model_unreachable`, `model_refused` (key, quota, content filter), `screen_lost` (Screen Mirroring or the screen source), `pointer` (the board's mouse is not paired, not plugged in or not moving), `timeout`, `start_failed`, `other`.

Boards that take no `ui` line get nothing new.
