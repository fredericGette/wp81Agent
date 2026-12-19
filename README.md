# wp81Agent

Fleet agent service of the Lumia 520 phones: reports to the `gettefr.firebasestorage.app` bucket and runs its commands.
Plan: `..\wp81Agent-plan.md`.

| Folder | What |
|---|---|
| `wp81Agent/` | `wp81Agent.exe`, the service (LocalSystem), clang-cl + CMake + Ninja (`cmake --preset arm32-windows`, `cmake --build build`) |
| `wp81CamAgent/` | `wp81CamAgent.exe`, the camera tool of the `camera` command (same toolchain), installed in `bin\` with `send-install.sh` |
| `wp81CamProbe/` | measurements for the camera rewrite (Phase 0 of `..\wp81Agent-camera-plan.md`), results in its README; not used by the fleet |
| `wp81Beacon/` | the app of the `beacon` command (.appx), installed with `send-install.sh <id> appx ...` |
| `tools/` | `add-phone.sh <ip> <id> <key.json>` (adds a phone to the fleet or updates it), `phone.sh` (test phone, `PHONE=` to override), `push.sh` (copies the exe to `C:\Data\wp81Agent\` on the phone), `send-cmd.sh <id> '<json>'`, `status.sh <id>`, `wait-cmd.sh <id>` (PC side, gsutil), `appx-prepare.py` (used by `gette_fr/tools/send-install.sh`), `stream-check.py <phone-ip> [seconds] [port] [raw]` (checks the live stream without a player) |

## Setup of a phone

```
tools/add-phone.sh <phone-ip> <phone-id> <path to key.json>      # tools/add-phone.sh 192.168.1.36 lumia-36 ../key.json
```

It copies the agent, its tools (wp81powertool, wp81CamAgent, wp81daylimit, wp81Equities) and the key, installs wp81Beacon and the service,
and waits for the first report. The phone needs wp81Sshd with the SSH key of the PC, and TH.exe. It refuses an id already used by
another phone, and a phone already set up with another id. Run it again with the same id to update a phone to the current builds (state
and settings are kept). Not set by the script: `LimitUser` / `LimitPassword` (`limit`) and `market\euronext_storage.json` (`market`).

The agent alone, by hand:

```
tools/push.sh                                             # wp81Agent.exe -> C:\Data\wp81Agent\
scp key.json user@<phone>:C:/Data/wp81Agent/key.json      # service account key (shared by all phones)
ssh user@<phone> "mkdir C:\Data\wp81Agent\bin & copy C:\Data\Users\Public\wp81powertool.exe C:\Data\wp81Agent\bin\"
ssh user@<phone> "reg add HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters /v Id /t REG_SZ /d lumia-garage /f"
ssh user@<phone> "C:\Data\wp81Agent\wp81Agent.exe install & sc start wp81Agent"
```

Registry `HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters`: `Id` (required), `Bucket` (`gettefr.firebasestorage.app`),
`KeyPath` (`C:\Data\wp81Agent\key.json`), `Powertool` (`C:\Data\wp81Agent\bin\wp81powertool.exe`, for `--ntp`), `PollSec` (60),
`LimitUser` and `LimitPassword` (SSH account of the PC for `limit`, read before each run), `MarketTime` (`17:30`),
`CameraPort` (5000, 0 = no live stream), `CameraMinBattery` (20, see `camera`; `CameraSleepBattery` before 0.13).
Debug: `DebugTimeScale` (divides the offline durations: 120 makes 1 h → 30 s and 6 h → 3 min; the wake window is at least 90 s),
`DebugOffline` (1: every poll fails, read before each poll), `DebugMarketWeekend` (1: market scans on Saturday and Sunday too).
Except for the ones read each time, a change needs a restart of the service.
Log: `wp81Agent.log` (1 MiB, then `.log.old`), in `D:\Documents\wp81Agent\` when the phone has a microSD card (0.8), otherwise in
`C:\Data\wp81Agent\`. The place is chosen for each line: the lines written while the card isn't usable (not mounted yet at boot,
removed, full) are in the `C:` file.
Files in `C:\Data\wp81Agent\`: `state.json`, `market\` (`euronext_storage.json`, the
tracked stocks, and the scans not uploaded yet), `camera\` (pictures and videos not uploaded yet).

From the phone console: `wp81Agent.exe probe token | report | poll`.

## Phase 1: core (2026-12-11)

- Every `PollSec`: `GET commands/<id>.json` → if present, `DELETE` with `x-goog-if-generation-match` (a command written
  in between is kept for the next poll) → handled; then `PUT devices/<id>.json`. A command that isn't implemented is
  reported as `unknown_command` (`bad_parameters` for a non-JSON body).
- Sensors in the report (0.11), each `null` when it can't be read: `batteryTemperature` (°C), `light` (lux, or `"saturated"` in very
  bright light), `proximity` (`true` = something is in front of the sensor). Read at each report, with timeouts because the sensors may
  send nothing in connected standby.
- Token: JWT RS256 (BCrypt) signed with the **server time** (`Date` header of the responses; a `HEAD` first when it isn't
  known yet), so a wrong phone clock after a power off doesn't block the token. Cached 55 min; a 401 fetches a new one.
  After the first success of a boot (or a clock gap > 60 s), `wp81powertool --ntp` sets the phone clock when it differs.
- Screen: unlock retried at boot (until ~30 s uptime), minimum brightness, unlocked again (screen on) at every poll. Since 0.9 the minimum
  is also set again at every poll: a lock / unlock of the screen puts the panel back to "low" (21 % instead of 3 %).
  During the `camera` command the LCD is off (0.10, see "Phase 4").
- Offline: the time without success is measured with the **PMIC RTC** (counts while the phone is off). After 1 h: alarm +6 h
  and power off (`offlineStep` 1 in state.json); each wake tries for 10 min, then +12 h, then +24 h repeatedly; the first
  success reports `offline_recovered` and resets the step.
- The time spent powered off doesn't count as offline: after a boot the phone always tries for 1 h before its first offline
  sleep. (Fixed in 0.3: after a night off, the first failed poll, before Wi-Fi was up, powered the phone off for 6 h.)


## Phase 0: feasibility (2026-12-11, phone 192.168.1.34)

The exe carries the probes: `wp81Agent.exe probe <rtc | alarm | poweroff | reboot | unlock | launch | appstate | deploy-pm |
remove-pm | deploy-th | run>` (from SSH), or in the service context with the one-shot registry value `ProbeAction`
(`HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters`, deleted before it runs, at service start after `BootDelaySec`).
`ProbeAumid` makes the service launch an app at boot. Log: see "Setup of a phone".

| Check | Result |
|---|---|
| Power off from the service | OK: `InitiateSystemShutdownExW` (SeShutdownPrivilege) really powers off (no reboot; still off 2.5 min later). |
| RTC alarm boots the phone after that power off | OK, twice: the phone boots ~12 s after the alarm, the service starts at uptime 18 s. The alarm is consumed (no alarm, status 0 at boot). |
| Lock screen dismissed by the auto-start service at boot | OK with retries: `RequestScreenUnlock` fails with `0x800106D9` at uptime ~23 s, succeeds at ~29 s. Retry every 5 s. |
| Launch an appx before any user interaction | OK: `ActivateApplication` hr=0, state running, at uptime ~30 s after an RTC wake. |
| Task switcher close shows "terminated", not "suspended" | OK (`tools/appstate-test.sh`): Start → **suspended** (3); long press Back + X 4 s later → process gone, `GetPackageExecutionState` = unknown (0) with hr `S_FALSE` (not 4, which `/close` gives). |
| Deploy an unsigned .appx with PackageManager from the service | **No**: `AddPackageAsync` fails with `0x800B0100` (TRUST_E_NOSIGNATURE); DevelopmentMode gives `0x80070057`. `RemovePackageAsync` doesn't see sideloaded apps (`0x80073CF1`). |
| Fallback: the API TH.exe uses | TH.exe calls the phone package manager service (`CLSID_PMSvc`, `IPMDeploymentManager::BeginDeployPackage`). Running `TH.exe <appx> -di` from the service works (exit code 0, app launches). |
| CreateService + StartService without reboot | OK (`wp81Agent.exe install` + `sc start` as LocalSystem). |

Consequences for the next phases:
- **appx install = `TH.exe <appx> -di`** run as a child process (exit code 0 = OK, the HRESULT otherwise). The package must
  have a **higher version** than the installed one (same version: `0x81030137`, "not applicable for application update"),
  so `tools/send-install.sh` must bump it; and the app must be **closed first** (running: `0x80070005`).
- `FindPackagesByPackageFamily` doesn't return sideloaded packages: the package full name is found from the folder in
  `C:\Data\Programs\WindowsApps\` (as in wp81LaunchApp).
- The clock isn't reliable after a power off (the SyncWall log shows boots dated 2015-01-14): no local date is trusted before
  NTP succeeds, and every alarm is a delay relative to the RTC (which has no calendar origin).
- **Beacon stop rule** (agreed): the task switcher suspends the app before the X closes it, and the OS may also kill a
  suspended app for memory, so both look like running → suspended → gone. The user stopped beacon only if the app is gone
  (state 0 or 4) **within 30 s of being suspended**; suspended longer → resume it, gone later → relaunch it.
- Log lines are written through (`FlushFileBuffers`): the phone may power off right after them.

## Phase 2: install (2026-12-11)

`gette_fr/tools/send-install.sh <id> <exe|service|appx> <file> [name] [start] [args]` uploads to `apps/<name>/` and queues
the command. Give `name` explicitly when the file name has dots (`wp81LlvmDxTest_1.0.0.0_ARM.appx` → `wp81LlvmDxTest`).
For an appx it first runs `tools/appx-prepare.py`: the package is repacked (unsigned, makeappx.py) with the version
`<major>.<minor>.<days since 2020-01-01>.<minute of the day UTC>`, always higher than the installed one, and the command
gets `"identity":"<Identity Name>"` so that the agent can close the running app.

On the phone (`install.cpp`): download streamed to `download\<name>.part`, SHA-256 (BCrypt), then
- exe → `bin\<name>.exe` (previous kept as `.exe.old`),
- service → `services\<name>\<name>.exe`; existing: stop (30 s, then kill), replace, reconfigure (start type, args),
  start, wait for RUNNING (30 s), otherwise rollback to `.old` and restart it; new: CreateService + start, removed again
  if it doesn't run,
- appx → close the app (newest package folder of `identity`: suspend, then terminate), `TH.exe <file> -di`, or `-usload` (0.7) when
  the installed copy is in `C:\Data\Programs\WindowsApps\`, i.e. was deployed from the PC: `-di` can't update it (`0x80073CF9`).
  If the option chosen fails, the other one is tried.

The result goes in `status` (`installed` / `install_error` / `bad_parameters`), `error` and `lastInstall` (kept in state.json).
Install never changes the active command.

Verified on lumia-34: exe install and update; wrong sha256 → `install_error`, nothing changed, download deleted; service
named wp81Agent → `bad_parameters`; new service (demand) → RUNNING; update (auto) → RUNNING, AUTO_START, `.old` kept;
a non-service exe as update → `StartService error 1053; rolled back to the previous version`, old one RUNNING; appx while
the app runs → closed, updated (1.0.2536.1302), launches.

Finding: every installed version of a package leaves its folder in `C:\Data\Programs\WindowsApps\`. The installed one is the
**highest version**; the first folder found can be an old one, and Suspend/Terminate on that name do nothing (the app stays
running). wp81LaunchApp has this bug (its `/close` fails after an update); the agent picks the highest version.
(No install has to be deferred during a beacon window: every command is rejected while beacon is active.)

## Phase 3: supervisor, stop, limit, market (2026-12-12)

Sources: `agent.cpp` (main loop, poll, offline), `state.cpp` (configuration, state.json), `supervisor.cpp` (the one child
process), `tasks.cpp` (commands). The main loop waits for the service stop, the end of the child or the next deadline, so
polls go on while a child runs.

- **Supervisor**: the child runs in a job object (killed with its own children, also if the agent dies); stdout and stderr go
  to the log line by line (`  | ...`). `lastExit` in the report: `{"exe","code","time"}` of the last run. A new valid command,
  a power off or a service stop kills it; installing a new version of its exe stops it, and the command runs it again.
- A refused command (`bad_parameters`) leaves the active one running. An accepted one is reported once as `accepted`, then as
  `running`, or `execution_error` with the last line printed by the tool until a run succeeds.
- **stop** `{"cmd":"stop","at":"2026-12-13T09:00"}`: `at` is at least 2 min and at most a year ahead. The phone is idle on wake, even if
  the user turned it on earlier (the pending alarm is then disabled).
- **limit** `{"cmd":"limit","host":"...","target":"...","max_slots":72,"message":"..."}`: `max_slots` and `message` are optional. One run
  in every 5-minute slot (aligned on the clock, as wp81daylimit counts distinct slots), one poll after each run. The message
  can't contain ``" % $ ` \``, because it goes in a command line of the PC. The password is masked in the log. wp81daylimit keeps
  its counters in `D:\Documents\wp81dailylimit\` and doesn't create this folder (without it the limit is never reached): the
  agent creates it, and reports `execution_error` if it can't (phone without an SD card).
- **market** `{"cmd":"market"}`, with an optional `action`: `buy` (`ticker`, `app`), `sell`, `delete` (`ticker`), `add` (`ticker`, optional
  `categories`; on a tracked ticker it replaces them). The edit is done by `wp81Equities.exe --buy | --sell | --add | --delete`; if it
  fails, the active command doesn't change. Scan at `MarketTime` from Monday to Friday, or at once if market is activated later
  that day; 3 attempts; upload to `public/market/<date>.json` (kept on the phone and retried until it succeeds). The phone stays
  awake 10 min after a wake, a scan or a command, then powers off until the next scan (it stays on if that is less than 5 min
  away).

To prepare a phone: install `wp81Equities` and `wp81daylimit` (`send-install.sh <id> exe ...`), then for market copy an existing
`euronext_storage.json` to `C:\Data\wp81Agent\market\` (or build it with `add` commands), and for limit:
`reg add HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters /v LimitUser /t REG_SZ /d <user> /f` and the same for `LimitPassword`.

## Camera since agent 0.13: continuous recording (2026-12-16, all 4 phones)

Plan and decisions: `..\wp81Agent-camera-plan.md`. Built with `cmake --preset next` and `cmake --build build-next` in `wp81Agent/` and `wp81CamAgent/` (the preset is a Release build for the camera:
`build/` holds a copy of the tested files, which `add-phone.sh` deploys; copy them again after a change, don't build there). The 0.12 pair is in
`old-0.12/`, and on each phone as `wp81Agent-<version>.exe` and `bin\wp81CamAgent-0.12.exe`. The agent 0.13 needs the new wp81CamAgent and the driver
`wp81rawcam` (demand start, installed by `add-phone.sh`; the phone must be in test-signing mode). wp81CamAgent still has the modes of the agents up to 0.12.

- `{"cmd":"camera"}`, no parameter: `mode`, `interval` and `duration` give `bad_parameters`, also for an old command kept in state.json.
- The agent runs `wp81CamAgent run -o <dir> -p <port> -c`, which owns the port and runs the recorder (`record`) or the stream in a process of its own.
- Segments of a minute in `D:\Documents\wp81Agent\camera\YYYYMMDD\YYYYMMDD-HHMMSS.mp4`, a 320x240 `.jpg` with the first one of each quarter of an
  hour (`last-thumbnail` remembers which quarter is done). Uploaded oldest first to `cameras/<id>/` and, after its segment, `cameras/<id>/thumbs/`.
- Below 100 MB free on the card, the oldest segments are dropped. No card: `execution_error: camera: no microSD card`, tried again every minute.
- Polls go on during the recording, not during a stream. No offline backoff while recording.
- Stop (new command, `install`, service stop, stream client): the end of its stdin; the current segment is kept, shorter. Killed after 15 s.
- Battery below `CameraMinBattery` (20) without a charger: status `camera_low_battery`, starts again on a charger.
- Report: `camera` block: `waiting` (segments), `waitingMB`, `dropped`, `freeMB`, `lastSegment`, `exposureMs`, `iso`.
- Log: nothing per segment, except the unusual ones; one line per hour for the uploads.

Verified on lumia-34 (2026-12-16): segments, thumbnails, order of the uploads; stream in both formats during a recording (first data after 3 to 4 s,
30 fps, nothing lost); old command refused; failing uploads (wrong bucket) then recovery in order; card nearly full (filler file); new command and service
stop during a recording (1 to 2 s); recorder killed while the sensor is in standby, 3 times: the next start works.
Heat with uploads (1 h 36, evening, by lamp light, LCD off, charger; room temperature not noted): battery 36 to 38 °C, 100 %; 100 segments in a row without a gap, largest 687,698 bytes.
On lumia-blanc: a 35 s recording, without uploads. On lumia-sam and lumia-garage only the update and the start of the driver were checked, no recording.
Not tested: Wi-Fi really off, card removed, low battery, `install` during the recording, stream during a 6 s exposure, reboot during a recording, VLC.

## Phase 4: camera, agents up to 0.12 (2026-12-12)

Sources: `camera.cpp` in the agent (command, upload thread), `wp81CamAgent/` (camera).

- `{"cmd":"camera","mode":"photo","interval":5}` or `{"cmd":"camera","mode":"video","duration":3,"interval":10}`, in whole minutes:
  interval 1 to 10080, duration 1 to 5 and at most the interval. Pictures are 2592x1936 JPEG (~1.2 MB), videos 720p30 H.264 at
  2.8 Mbit/s without sound (~20 MB per minute).
- Files go to `cameras/<id>/YYYYMMDD-HHMMSS.jpg|.mp4` (readable by the owner only, on the `ederic_camera` page; deleted after 30 days;
  `public/camera/` before 0.12). A worker thread uploads
  them, oldest first, and retries every minute. Above 1 GB waiting on the phone, the oldest ones are dropped.
- Each file comes with a thumbnail, `YYYYMMDD-HHMMSS-thumb.jpg`: the picture, or the frame 1 s after the start of the video (second
  keyframe: the first frame is always black, the exposure isn't set yet), as a JPEG of at most
  320x240 with the same proportions (320x239 for a picture, 320x180 for a video; a few KB). It is uploaded before its file ('-' sorts
  before '.'). wp81CamAgent makes it in a worker of its own (`Thumbnail.cpp`: WIC, and the H.264 decoder of the phone in software),
  in less than 1 s; if that fails, the file is uploaded without it and the log says `no thumbnail`. Needs no new agent, only wp81CamAgent.
- Live stream: `http://<phone>:5000/` (VLC) or raw H.264 on the same port, without a password, for the local network. A client ends the
  current recording (the file is kept) and suspends the schedule until it leaves. A client that reads nothing for 10 s is dropped.
- No poll during a recording or a stream: a command sent meanwhile is taken at the end of it. Before each recording the tool prints
  `REC_WAIT`, and the agent answers `GO` after a poll. Back-to-back recordings have a gap of 1 to 8 s between them.
- A failed capture ends the tool; the agent starts it again after 60 s, and after 3 failures waits for the next interval.
  `execution_error` with the reason until a capture succeeds.
- Interval of 60 min or more and battery below `CameraSleepBattery`: 10 min after a capture the phone powers off, with the alarm
  2.5 min before the next one (boot, and Wi-Fi that is often up at the second poll only). `cameraNext` in state.json keeps the schedule.
- The LCD is off while `camera` is the active command (0.10): `IOCTL_LCD_POWER_ON_OFF` of the panel driver, not a lock, which would put
  the phone in connected standby. Asked again at every `PollSec`, so a screen lit with the power button goes off within a minute. It is lit
  again as soon as another command replaces `camera`, and when the service stops. By hand: `wp81Agent.exe probe panel [on|off]` (without argument: asks the driver if the LCD is on).
- The tool takes nothing before the first successful poll of a boot (the file names need the right date).

Findings:
- A MediaCapture session without app identity leaks ~10 MB and 60 to 150 handles, even when it is closed and Media Foundation is shut
  down. So `wp81CamAgent` runs each picture, recording or stream in a **worker process** (itself, `worker ...`; the client socket is
  inherited). The main process stays at 0.4 MB.
- When another process holds the camera, the worker ends with `0xC0000420`; the next try works once the camera is free.

Verified on lumia-34: photos every minute; 1 min videos back to back with uploads in parallel (10 s per file); command sent during a
recording; stream from idle and during a recording (30 fps, no packet lost); tool replaced by `install` during the command, schedule
kept; camera busy, then recovery; hourly mode with `DebugTimeScale` 6: power off, wake by the alarm, command resumed, next picture.
LCD off (agent 0.10, lumia-garage, 2026-12-13): pictures, uploads and live stream (30 fps) go on; lit by hand, off again at the next check;
lit again when the service stops. Not tested with it: recordings, the power button, the change to another command.
Not tested: VLC itself, a 5 min recording, 3 failures in a row, the 1 GB limit.

## Phase 5: beacon (2026-12-12)

Sources: `beacon.cpp` (schedule, window), `volume.cpp` (phone volume, PhoneAudio.dll), `wp81Beacon/` (app).

- `{"cmd":"beacon","at":"2026-12-13T09:00"}`: `at` is at least 2 min and at most a year ahead. Refused with `execution_error` if wp81Beacon
  isn't installed. The phone powers off at once (it stays on if `at` is less than 5 min away), starts 1 min early, and signals from
  `at` for 10 min: maximum brightness and volume, and the app's 3 s of black/white flashes, siren and vibration every minute. Then volume and
  brightness go back, and it powers off until the same local time of the next day.
- Every command, `install` and `stop` included, is refused with `rejected_beacon_active`. Only the user ends beacon, by closing the app
  in the task switcher **during the window**; the phone is then idle.
- App gone within 30 s of being suspended → closed by the user. Suspended longer → activated again. Gone otherwise → started again.
- The due time is in RTC seconds (`beaconRtc` in state.json), so the window needs neither the network nor the right clock. No offline backoff
  while beacon is active. A phone turned on by hand between two windows stays on 10 min, then powers off again.
- On a charger: see "Power off and charger" below.
- To end beacon without touching the phone (SSH): `sc stop wp81Agent`, delete `C:\Data\wp81Agent\state.json`, `sc start wp81Agent`.

### Power off and charger

On a charger the phone can't stay off: it starts again about 20 s after the power off, and the boot clears the alarm. So the agent never
powers off while a charger is connected (`StayOnCharger`, ON_LINE flag of the battery driver, checked every minute), and does it
within a minute or so once unplugged:
- **beacon**, **market**, **camera** (long intervals): stay on until the next window, scan or capture.
- **stop**: stays the active command (`running`, replaced by any new command) until `at`, then idle.
- **offline**: goes on polling every minute instead of sleeping 6, 12 or 24 h. The active command runs, unless the phone was already woken
  from an offline sleep: it is then suspended until the connection is back, as on battery.

Verified on lumia-34 (agent 0.6, plugged in): `stop` (running until `at`, then idle), `market`, `camera` every hour, offline trigger and
offline wake window, with scaled durations: no power off. With a
`beacon`: unplugged while the phone stays on → power off within a minute.

Probes: `probe volume [<type> <0..1>]` (type 0 ringer, 1 media, 2 call), `probe brightness min|max`, `probe charger`.

Verified on lumia-34 (agent 0.5, on its charger): signals (screen captures: 3 s signal every minute); `install` rejected; another app
opened over the beacon → resumed after 30 s; app closed while running → started again; app closed 7 s after being suspended → idle, volume
and brightness restored (done with `probe launch` / `probe close`, not by hand in the task switcher); window without network
(`DebugOffline`); repeated windows with `DebugTimeScale` 144 (a "day" of 10 min, 90 s windows); date in the past; next day computed
from the clock; staying on with the charger.
Verified by hand on lumia-34, on battery (agent 0.6, 2026-12-12): beacon sent for 18:08, phone unplugged at 17:54 → power off for 749 s;
the alarm woke it (service started at 18:07:28, 30 s after the alarm), app running at 18:08:02, signals seen by the user; closed with
the X of the task switcher → gone 2 s after being suspended: idle, volume and brightness restored.
Not tested: a full 10 min window at real scale, and the wake on the next day after it.
