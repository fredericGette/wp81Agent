# wp81CamProbe

Measurements for the camera rewrite (`..\..\wp81Agent-camera-plan.md`, Phase 0), made on lumia-34 on 2026-12-14, in the evening, indoors, on battery.
Not used by the fleet, and kept apart from `wp81CamAgent` because `add-phone.sh` deploys the exe of that folder.

Build: `cmake --preset arm32-windows`, `cmake --build build` (optimised: the preset of wp81CamAgent builds with `/Od`).
On the phone: `C:\Data\wp81Agent\probe\wp81CamProbe.exe encode | photo | preview | raw` (options: top of each `src/Probe*.cpp`).
`samples/` (pictures of a home, not for git): A photo path, B preview path, C raw next to a photo at the same exposure.

## Results

| # | Test | Result |
|---|---|---|
| 1 | Hardware encoder driven directly, 1440x1080 High, level 4.0 | OK, 30 to 110 ms per frame. Told 1 fps its rate control skips frames; told 30 fps with 30 times the bit rate and CBR (`-scale 30 -rc 0`) it keeps them, except sometimes one or two in the first three segments |
| 1b | Header | Says 1440x1080 itself (checked with ffmpeg): nothing to correct |
| 2 | One keyframe per segment, 697 KB | One keyframe: always. Size: steady but ~5 % above the rate asked: 732 KB for 93 kbit/s, 660 to 680 KB for 84 kbit/s (synthetic frames). The second segment after a start is larger (750 to 830 KB): unused bits of the first one are carried over |
| 3 | Picture | See `samples/`. Night not judged (the lamps were on) |
| 4 | Time between two photos | **Fails: 1.4 s at 2592x1936, 1.3 s at 2048x1536** + reading and scaling (0.3 s, could run in parallel). NV12 available. Low-lag API: no faster. Photo sequence API: not supported (0x80070032) |
| 5 | Time per photo, capture call only | Exposure + ~1.35 s: 1 s -> 2.3 s, 2 s -> 3.5 s, 4 s -> 5.6 s |
| 6 | Raw path | 6 s exposure: one frame every 6.25 s, continuous (6 frames skipped + 1 kept). 0.97 s exposure: one every 0.97 s. Development to 1440x1080 in C++ on 2 threads: 0.4 s. Same framing as a photo, close look once the white balance is fitted to a photo |
| 7 | Leak per photo | 7.5 MB per photo, **found and worked around**: flat over 120 photos |
| 8 | 3 h on a charger | **Not done**: the phone wasn't on a charger. (89 % -> 56 % in 55 min of tests on battery, 37 °C) |

## Raw path on a charger (2026-12-14, 22:40 to 23:08)

| What | Result |
|---|---|
| All the frames of the sensor (25 to 30 per second), 1 kept | Battery 41 -> 44 °C in 3 min: abandoned. Developed in 0.41 s |
| Sensor slowed to 1 fps (SMIA 0x0340 = 60742 lines, written after each exposure command) | One frame every 1000 ms, whatever the exposure |
| `wp81CamAgent record`, 1 fps, 0.12 to 0.18 s of development | 45 -> 47 °C in 6 min, then 48 °C with encoder tests in parallel. Not stabilised |
| Nothing running, still charging | 48 -> 46 °C in 2 min |
| Battery level | 48 -> 68 % in 28 min: the recording doesn't prevent charging |
| Black level | Wanders by ~20 units with the sensor corrections off; steady at 64 with them on (0x0B04 to 0x0B06 = 1) |
| Process killed during a capture | The driver closes the session, the next one works |
| Encoder, noisy raw frames | CBR (0) skips up to half of the frames; PeakVBR (1) none, 662 KB for 630 asked, from the first segment |

3 h of `wp81CamAgent record` on a charger, battery full, 2026-12-16, room at 21.6 °C (21.3 at the end):

| What | Result |
|---|---|
| Temperature | 36 °C at the start, 43 after 20 min, 44 to 46 from 1 h 20 to the end. Idle afterwards: 42 after 2 min, 38 after 25 min, 37 after 32 min |
| Battery level | 97 to 100 %, in cycles: the charger tops it up |
| Recording | 182 files, 10,821 frames in the 181 whole segments, none skipped; 18 MB of memory |

Heat of each part, same day, one after the other without a pause, on the charger, room at 20.9 °C at 14:29, 21.6 at 15:50, after the end. `wp81CamAgent record -stage 1`, `-stage 2`, then all:

| What runs | Battery, after the first 10 min (4 for the second) | CPU |
|---|---|---|
| Nothing (earlier, after the 3 h run) | 37 to 38 °C | |
| Camera only, 25 min | 42 to 43 °C, mean 42.9 | 1 % of one core |
| + development, 25 min | 43 to 44 °C, mean 43.6 | 27 % |
| + encoder and files, 30 min | 45 to 47 °C, mean 45.8; 47 at the last reading, maybe still rising. 45 to 46 already before the charger started to top up the battery | 28 % |

The last part is also the longest run of the corrected bit rate: 30 segments, the 29 full ones 558 to 682 KB, no skipped frame.

**Sensor in standby between the frames** (`record`, the default since the evening of 2026-12-16, `-nostandby` without: SMIA 0x0100 = 0 after each frame, 1 in time for the next one; the sensor stays powered
and the VFE runs). The frame comes 233 ms after the wake-up for an exposure of 200 ms. No skipped frame, same picture. Not used above 0.7 s of
exposure, so no gain at night. The sensor is woken up before the usual stop sequence. Not tested: the process killed during a standby.

Whole recorder, exposure 0.27 s, 35 min each, battery at 100 %, room at 21.5 °C:

| What | Battery, after the first 10 min |
|---|---|
| Standby, LCD on | 41 to 43 °C, mean 42.2 |
| Standby, LCD off (`wp81Agent.exe probe panel off`) | 40 to 42 °C, mean 41 |
| Standby, LCD off, back cover removed (room at 21.6 °C) | 37 to 39 °C, mean 38. It is the temperature of the battery, now in the open air: the processor may gain less |

The LCD was on (3 %) in all the measurements above this paragraph; the agent turns it off during its `camera` command.

**Night**, 45 min, exposure 3.4 then 5.75 s (no standby), 10 to 18 frames per minute, LCD off, cover on, room at 21.1 °C: 38 to 39 °C. Cooler than by
day: six times less frames to develop and encode. 9 segments of 45 were too big (up to 978 KB): the first frame takes 55 to 250 KB and the limiter
only acted at the 10th. Since then, above 2 s per frame, what is left of the minute is shared again before each frame: 14 full segments of 19 to 29 or
10 to 11 frames, 602 to 671 KB, no skipped frame, with a first frame up to 358 KB and a light switched during a segment.

Not tested: uploads in parallel, a hot room, a sudden change of light by day.

## Findings

- **The leak**: `DemuxMFT0.dll` cuts each photo buffer in 4 samples, passes them to `nokia_mft_still.dll`, and loses 2 references per stream
  (the samples returned by `ProcessOutput`, and at +0x615A the buffer pointers overwritten by `GetBufferByIndex`). `StillFilter.cpp` hooks
  `ProcessOutput` of the still filter and releases these 8 references after each photo. Without it the process dies after ~45 photos.
- The software filters of `nokia_mft_still.dll` (noise, vibrance) take 0.3 s per photo; `StillFilter.cpp` turns them off with their attributes.
- Photos without a preview take 0.73 s, but are black: nothing sets the exposure.
- **The 4:3 preview** (1024x768 NV12, `preview`): the plan only considered the 16:9 video output. Full view of the sensor, 16 fps in a dim room, no mode
  switch, no leak. `-encode` averages all the frames of each second: 10 segments in a row of exactly 60 frames, 60 MB, 30 ms of encoding per frame.
  The exposure can't be set (the manual exposure only applies to photos): the camera's automatic exposure decides.
- **Each forced keyframe adds the bit rate once more** (PeakVBR, `-gop 1000`): 11 KB per frame in the first segment, then 22, then 32. A change of the
  bit rate resets it, if it comes after the keyframe: 3 % on the frame that follows (`-nudge 1`) gives 660 to 708 KB, evenly; on the keyframe itself
  (`-nudge 0`) it stays doubled. `-gop 60` is also right, but only for segments of exactly 60 frames. `-halve 20` reproduces the fault of the 3 h run.
- Changing the bit rate before each frame (`-budget`) respects the size, but loses up to 12 frames of 60: correct it between segments instead.
