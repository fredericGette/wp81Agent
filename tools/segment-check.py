#!/usr/bin/env python3
"""Checks the segments of the camera: segment-check.py <file.mp4 or folder>... [--png <folder>]

Size, profile and level, single keyframe first, decoded size and number of frames, times, duration, and size in bytes.
Between the files of a folder: gaps. --png: the middle frame of each file. Needs PyAV (pip install av pillow)."""
import datetime
import os
import sys

import av

MAX_BYTES = 697500  # 93 kbit/s during a minute


def check(path, png):
    problems = []
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        head = f.read(65536)
    if not 0 < head.find(b"moov") < (head.find(b"mdat") if b"mdat" in head else len(head)):
        problems.append("index not at the start")
    with av.open(path) as c:
        s = c.streams.video[0]
        packets = [p for p in c.demux(s) if p.size]
        times = [float(p.pts * p.time_base) for p in packets]
        ends = [float((p.pts + p.duration) * p.time_base) for p in packets]
        keys = [i for i, p in enumerate(packets) if p.is_keyframe]
        profile, level = s.profile, s.codec_context.extradata[3] / 10
        w, h = s.codec_context.width, s.codec_context.height
    with av.open(path) as c:
        frames = list(c.decode(video=0))
    if (w, h) != (1440, 1080) or any((f.width, f.height) != (1440, 1080) for f in frames):
        problems.append(f"{w}x{h}")
    if profile != "High":
        problems.append(f"profile {profile}")
    if level > 4:
        problems.append(f"level {level}")
    if keys != [0]:
        problems.append(f"keyframes {keys}")
    if len(frames) != len(packets):
        problems.append(f"{len(packets)} frames, {len(frames)} decoded")
    gaps = [b - a for a, b in zip(times, times[1:])] or [0]
    if min(gaps) < 0 or max(gaps) > 6.5:
        problems.append(f"time between two frames {min(gaps):.2f} to {max(gaps):.2f} s")
    if size > MAX_BYTES * max(ends[-1], 10) / 60 * 1.01:
        problems.append("too big")
    if png and frames:
        frames[len(frames) // 2].to_image().save(os.path.join(png, os.path.basename(path)[:-4] + ".png"))
    print(f"{os.path.basename(path)}  {size / 1000:6.1f} KB  {len(frames):3} frames  {ends[-1]:6.2f} s  "
          f"steps {min(gaps):.2f}-{max(gaps):.2f} s  key {packets[0].size / 1000:5.1f} KB  {profile} {level}  "
          + ("OK" if not problems else "PROBLEM: " + ", ".join(problems)))
    return ends[-1], bool(problems)


def main():
    args = sys.argv[1:]
    png = None
    if "--png" in args:
        i = args.index("--png")
        png = args[i + 1]
        del args[i:i + 2]
        os.makedirs(png, exist_ok=True)
    files = []
    for a in args:
        if os.path.isdir(a):
            files += [os.path.join(d, n) for d, _, names in os.walk(a) for n in names if n.endswith(".mp4")]
        else:
            files.append(a)
    if not files:
        sys.exit(__doc__)
    bad, end = 0, None
    for path in sorted(files, key=os.path.basename):
        try:
            start = datetime.datetime.strptime(os.path.basename(path)[:15], "%Y%m%d-%H%M%S")
        except ValueError:
            start = None
        if start and end and (start - end).total_seconds() > 2:
            print(f"    gap of {(start - end).total_seconds():.0f} s")
        duration, problem = check(path, png)
        end = start + datetime.timedelta(seconds=duration) if start else None
        bad += problem
    print(f"{len(files)} files, {bad} with a problem")
    sys.exit(bad != 0)


main()
