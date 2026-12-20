# wp81Agent

Fleet agent service for Lumia 520 phones (Windows Phone 8.1). Each phone reports its state to a Google Cloud Storage (GCS) bucket,
and runs the commands it finds there.

The bucket is the only link between the agents and the fleet management application: they never talk to each other directly. The
application can be a web application, a script or anything else that can read and write the objects of the bucket. It isn't part of this
repository; the scripts in `tools/` are enough to send commands and read reports by hand.

```
fleet management application  <-->  GCS bucket  <-->  wp81Agent on each phone
```

| Object in the bucket | Written by | What |
|---|---|---|
| `commands/<id>.json` | application | next command of the phone, deleted by the agent when it takes it |
| `devices/<id>.json` | agent | last report of the phone |
| `apps/<name>/<file>` | application | file to install (`install` command) |
| `cameras/<id>/` | agent | videos and thumbnails (`camera` command) |
| `public/market/<date>.json` | agent | market scans (`market` command) |

| Folder | What |
|---|---|
| `wp81Agent/` | `wp81Agent.exe`, the service (LocalSystem) |
| `wp81CamAgent/` | `wp81CamAgent.exe`, the camera tool of the `camera` command |
| `wp81CamProbe/` | camera measurements, results in its README; not used by the fleet |
| `wp81Beacon/` | the app of the `beacon` command (.appx) |
| `tools/` | PC side scripts |

## Build

clang-cl + CMake + Ninja, in `wp81Agent/` and in `wp81CamAgent/`:

```
cmake --preset next
cmake --build build-next
```

`build/` holds a copy of the tested files, which `add-phone.sh` deploys: copy them there after a change, don't build there.

## Tools

The scripts use gsutil. Those that access the bucket need its name in the `BUCKET` environment variable (`export BUCKET=<bucket>`), and stop
without it.

| Script | What |
|---|---|
| `add-phone.sh <ip> <id> <key.json>` | adds a phone to the fleet, or updates it |
| `send-cmd.sh <id> '<json>'` | sends a command |
| `status.sh <id>` | shows the last report |
| `wait-cmd.sh <id>` | waits for the command to be taken |
| `push.sh` | copies the exe to the test phone (`PHONE=<ip>`, default in `phone.sh`, the helpers shared by the scripts) |
| `stream-check.py <phone-ip> [seconds] [port] [raw]` | checks the live stream without a player |
| `appx-prepare.py` | repacks an .appx with a higher version, before an `install` command |

## Setup of a phone

The phone needs wp81Sshd with the SSH key of the PC, TH.exe, and test-signing mode (for the camera driver `wp81rawcam`).

```
tools/add-phone.sh <phone-ip> <phone-id> <path to key.json>
```

It installs the agent, its tools, the service account key, wp81Beacon and the service, then waits for the first report.
Run it again with the same id to update a phone: state and settings are kept.

Not set by the script:
- for `limit`: the registry values `LimitUser` and `LimitPassword`;
- for `market`: `C:\Data\wp81Agent\market\euronext_storage.json`, the tracked stocks (or build it with `add` commands).

### Settings

Registry `HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters`. Restart the service after a change, except for the values
marked *.

| Value | Default | What |
|---|---|---|
| `Id` | required | phone id |
| `Bucket` | required | GCS bucket, set by `add-phone.sh` from `BUCKET` |
| `KeyPath` | `C:\Data\wp81Agent\key.json` | service account key |
| `Powertool` | `C:\Data\wp81Agent\bin\wp81powertool.exe` | sets the clock (`--ntp`) |
| `PollSec` | 60 | poll period |
| `LimitUser`*, `LimitPassword`* | | SSH account of the PC for `limit` |
| `MarketTime` | `17:30` | time of the market scan |
| `CameraPort` | 5000 | live stream, 0 = none |
| `CameraMinBattery` | 20 | no recording below this level without a charger |
| `DebugTimeScale` | 1 | divides the offline durations |
| `DebugOffline`* | 0 | 1: every poll fails |
| `DebugMarketWeekend` | 0 | 1: market scans at the weekend too |

### Files on the phone

- `C:\Data\wp81Agent\`: `state.json`, `bin\`, `market\`.
- `D:\Documents\wp81Agent\` (microSD card): `camera\` (segments not uploaded yet) and `wp81Agent.log` (1 MiB, then `.log.old`).
  The log goes to `C:\Data\wp81Agent\` while the card isn't usable.

## How it works

- **Poll**: every `PollSec`, the agent takes `commands/<id>.json` from the bucket (and deletes it), then writes its report to
  `devices/<id>.json`.
- **Commands**: one is active at a time, and a new valid command replaces it. A refused command (`unknown_command`,
  `bad_parameters`) leaves the active one running. `install` never changes the active command.
- **Report**: an accepted command is reported as `accepted`, then `running`, or `execution_error` with the reason. `lastExit` is the
  last run of a tool, `lastInstall` the last install. Sensors that can't be read are `null`.
- **Clock**: tokens are signed with the server time, and alarms use the RTC, so a wrong phone clock after a power off isn't a problem.
- **Offline**: after 1 h without a successful poll, the phone powers off and wakes after 6 h, 12 h, then every 24 h, trying for
  10 min each time. Not while `beacon` is active or the camera is recording.
- **Charger**: the phone can't stay off on a charger, so the agent never powers it off while one is connected. It does so within about
  a minute once unplugged.

## Commands

### install

`{"cmd":"install","type":"exe","name":"wp81Foo","object":"apps/wp81Foo/wp81Foo.exe","sha256":"..."}`: installs a file that the
application has uploaded to the bucket first. `type` is `exe`, `service` or `appx`; `name` can only contain letters, digits, `_` and `-`.
A `service` also has `start` (`auto` or `demand`) and `args`, an `appx` has `identity` (its Identity Name, printed by
`appx-prepare.py`). The SHA-256 is checked on the phone, then:
- **exe**: goes to `bin\<name>.exe`, the previous one is kept as `.exe.old`.
- **service**: goes to `services\<name>\`, and is started. If it doesn't run, the previous version is restored.
- **appx**: the running app is closed, then the package is installed with TH.exe. It needs a higher version than the installed one
  (`appx-prepare.py` does it).

### stop

`{"cmd":"stop","at":"2026-12-13T09:00"}`: powers the phone off until `at` (2 min to a year ahead), then it is idle.

### limit

`{"cmd":"limit","host":"...","target":"...","max_slots":72,"message":"..."}`: runs [wp81daylimit](https://github.com/fredericGette/wp81daylimit) in every 5-minute slot. `max_slots`
and `message` are optional; the message can't contain ``" % $ ` \``. The phone needs a microSD card.

### market

`{"cmd":"market"}`: scans the tracked stocks with [wp81Equities](https://github.com/fredericGette/wp81Equities) at `MarketTime` from Monday to Friday, and uploads
`public/market/<date>.json`. The phone is powered off between the scans.

Optional `action`: `buy` (`ticker`, `app`), `sell`, `delete` (`ticker`), `add` (`ticker`, optional `categories`).

### camera

`{"cmd":"camera"}`: records continuously, in segments of a minute, on the microSD card (required).
- Segments are uploaded oldest first to `cameras/<id>/YYYYMMDD-HHMMSS.mp4`, with a thumbnail every quarter of an hour in
  `cameras/<id>/thumbs/`. Below 100 MB free on the card, the oldest ones are dropped.
- Live stream for the local network, without a password: `http://<phone>:5000/`, or raw H.264 on the same port. The recording and the
  polls are suspended while a client is connected.
  [wp81DxVidPlayer](https://github.com/fredericGette/wp81DxVidPlayer) plays it on another Lumia, with a menu of the phones running this
  command.
- The LCD is off while the command is active.
- Low battery without a charger: status `camera_low_battery`, recording starts again on a charger.

### beacon

`{"cmd":"beacon","at":"2026-12-13T09:00"}`: every day at this time, for 10 min, wp81Beacon flashes the screen with a siren and
vibration for 3 s every minute, at maximum brightness and volume. The phone is powered off between the windows.
- Every other command is refused (`rejected_beacon_active`). The user ends beacon by closing the app in the task switcher during
  the window.
- To end it over SSH: `sc stop wp81Agent`, delete `C:\Data\wp81Agent\state.json`, `sc start wp81Agent`.

## Debug

From the phone console: `wp81Agent.exe probe token | report | poll`, `probe panel [on|off]`, `probe charger`,
`probe volume [<type> <0..1>]` (0 ringer, 1 media, 2 call), `probe brightness min|max`.
