"""Reads the live stream of a phone for some seconds and checks it (no player needed).

python tools/stream-check.py <phone-ip> [seconds] [port] [raw] [-o file.ts]
HTTP (MPEG-TS) by default, raw H.264 with "raw". Prints the size, the packets lost, the frame rate and the keyframes."""
import socket, sys, time

args = sys.argv[1:]
out = None
if "-o" in args:
    i = args.index("-o")
    out = args[i + 1]
    del args[i:i + 2]
raw = "raw" in args
args = [a for a in args if a != "raw"]
host, seconds, port = args[0], float(args[1]) if len(args) > 1 else 10, int(args[2]) if len(args) > 2 else 5000

start = time.time()
s = socket.create_connection((host, port), timeout=20)
if not raw:
    s.sendall(b"GET / HTTP/1.1\r\nHost: phone\r\n\r\n")
data, first = bytearray(), None
while time.time() - start < seconds:
    chunk = s.recv(65536)
    if not chunk:
        print("closed by the phone")
        break
    data += chunk
    if first is None and len(data) > 200:
        first = time.time()
s.close()
print(f"{len(data) // 1024} KB, first data after {(first or 0) - start:.1f} s")

es = data
if not raw:
    header, _, body = bytes(data).partition(b"\r\n\r\n")
    print(header.split(b"\r\n")[0].decode())
    if out:
        open(out, "wb").write(body)
    es, last, lost, bad, pts = bytearray(), None, 0, 0, []
    for i in range(0, len(body) - 187, 188):
        p = body[i:i + 188]
        if p[0] != 0x47:
            bad += 1
            continue
        pid, afc, cc = (p[1] & 0x1F) << 8 | p[2], p[3] >> 4 & 3, p[3] & 15
        if pid in (0, 0x1FFF) or not afc & 1:
            continue
        payload = p[4 + (1 + p[4] if afc & 2 else 0):]
        if p[1] & 0x40 and payload[:3] != b"\0\0\1":
            continue  # PMT
        if last is not None and cc != (last + 1) & 15:
            lost += 1
        last = cc
        if p[1] & 0x40:
            t = payload[9:14]
            pts.append((t[0] >> 1 & 7) << 30 | t[1] << 22 | (t[2] >> 1) << 15 | t[3] << 7 | t[4] >> 1)
            payload = payload[9 + payload[8]:]
        es += payload
    span = (pts[-1] - pts[0]) / 90000 if len(pts) > 1 else 0
    print(f"TS: {bad} bad packets, {lost} lost, {len(pts)} frames in {span:.1f} s = {(len(pts) - 1) / span if span else 0:.1f} fps")
elif out:
    open(out, "wb").write(data)
types = {}
i = es.find(b"\0\0\1")
while i >= 0 and i + 3 < len(es):
    t = es[i + 3] & 31
    types[t] = types.get(t, 0) + 1
    i = es.find(b"\0\0\1", i + 3)
print("NAL units:", {({1: "slice", 5: "keyframe slice", 7: "SPS", 8: "PPS", 9: "AUD"}.get(k, k)): v for k, v in sorted(types.items())})
