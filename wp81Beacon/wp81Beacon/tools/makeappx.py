#!/usr/bin/env python3
"""Minimal replacement for MakeAppx.exe ("pack" only, unsigned) for Windows Phone 8.1 packages.

Produces the same ZIP layout as MakeAppx 8.1:
  - every entry uses a data descriptor (flag bit 3) and ZIP64 records,
  - payload files, then AppxManifest.xml, then AppxBlockMap.xml, then [Content_Types].xml,
  - AppxBlockMap.xml holds the SHA-256 of every 64 KiB block of each payload file + manifest.
Files are stored (not compressed), so the blockmap <Block> elements have no Size attribute.

Usage:
  makeappx.py --manifest AppxManifest.xml --out app.appx  DEST=SRC [DEST=SRC ...]
  (DEST is the path inside the package, e.g. Assets/Logo.png)
"""

import argparse
import base64
import hashlib
import os
import struct
import sys
import time
import zlib

BLOCK_SIZE = 64 * 1024

CONTENT_TYPES = {
    "png": "image/png",
    "jpg": "image/jpeg",
    "jpeg": "image/jpeg",
    "gif": "image/gif",
    "exe": "application/x-msdownload",
    "dll": "application/x-msdownload",
    "winmd": "application/octet-stream",
    "pri": "application/octet-stream",
    "cso": "application/octet-stream",
    "txt": "text/plain",
    "xml": "application/vnd.ms-appx.manifest+xml",
}


def dos_datetime(t):
    lt = time.localtime(t)
    dos_time = (lt.tm_hour << 11) | (lt.tm_min << 5) | (lt.tm_sec // 2)
    dos_date = ((lt.tm_year - 1980) << 9) | (lt.tm_mon << 5) | lt.tm_mday
    return dos_time, dos_date


def xml_escape(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


class AppxWriter:
    def __init__(self, path):
        self.f = open(path, "wb")
        self.entries = []  # (name, crc, size, offset)
        self.dos_time, self.dos_date = dos_datetime(time.time())

    def add(self, name, data):
        name_bytes = name.encode("utf-8")
        offset = self.f.tell()
        crc = zlib.crc32(data) & 0xFFFFFFFF
        # Local file header: version 4.5, flag 0x08 (data descriptor), stored, sizes in the descriptor.
        self.f.write(struct.pack("<IHHHHHIIIHH", 0x04034B50, 45, 0x0008, 0,
                                 self.dos_time, self.dos_date, 0, 0, 0, len(name_bytes), 0))
        self.f.write(name_bytes)
        self.f.write(data)
        # ZIP64 data descriptor.
        self.f.write(struct.pack("<IIQQ", 0x08074B50, crc, len(data), len(data)))
        self.entries.append((name_bytes, crc, len(data), offset))
        return 30 + len(name_bytes)  # LfhSize used by the blockmap

    def close(self):
        cd_offset = self.f.tell()
        for name_bytes, crc, size, offset in self.entries:
            extra = struct.pack("<HHQQQ", 0x0001, 24, size, size, offset)
            self.f.write(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 45, 45, 0x0008, 0,
                                     self.dos_time, self.dos_date, crc, 0xFFFFFFFF, 0xFFFFFFFF,
                                     len(name_bytes), len(extra), 0, 0, 0, 0, 0xFFFFFFFF))
            self.f.write(name_bytes)
            self.f.write(extra)
        cd_size = self.f.tell() - cd_offset
        z64_eocd_offset = self.f.tell()
        n = len(self.entries)
        self.f.write(struct.pack("<IQHHIIQQQQ", 0x06064B50, 44, 45, 45, 0, 0, n, n, cd_size, cd_offset))
        self.f.write(struct.pack("<IIQI", 0x07064B50, 0, z64_eocd_offset, 1))
        self.f.write(struct.pack("<IHHHHIIH", 0x06054B50, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                 0xFFFFFFFF, 0xFFFFFFFF, 0))
        self.f.close()


def block_map_entry(name, data, lfh_size):
    blocks = []
    for i in range(0, len(data), BLOCK_SIZE):
        digest = base64.b64encode(hashlib.sha256(data[i:i + BLOCK_SIZE]).digest()).decode("ascii")
        blocks.append('<Block Hash="%s"/>' % digest)
    return '<File Name="%s" Size="%d" LfhSize="%d">%s</File>' % (
        xml_escape(name.replace("/", "\\")), len(data), lfh_size, "".join(blocks))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", required=True, help="AppxManifest.xml to put in the package")
    parser.add_argument("--out", required=True, help="output .appx")
    parser.add_argument("files", nargs="*", help="DEST=SRC payload files")
    args = parser.parse_args()

    payload = []
    for spec in args.files:
        if "=" not in spec:
            parser.error("payload must be DEST=SRC: " + spec)
        dest, src = spec.split("=", 1)
        dest = dest.replace("\\", "/").lstrip("/")
        if dest.lower() in ("appxmanifest.xml", "appxblockmap.xml", "[content_types].xml"):
            parser.error("reserved package path: " + dest)
        with open(src, "rb") as f:
            payload.append((dest, f.read()))

    with open(args.manifest, "rb") as f:
        manifest = f.read()

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    writer = AppxWriter(args.out)
    block_map = []
    extensions = set()
    for dest, data in payload + [("AppxManifest.xml", manifest)]:
        lfh_size = writer.add(dest, data)
        block_map.append(block_map_entry(dest, data, lfh_size))
        ext = os.path.splitext(dest)[1][1:].lower()
        if ext:
            extensions.add(ext)

    block_map_xml = ('<?xml version="1.0" encoding="UTF-8" standalone="no"?>\r\n'
                     '<BlockMap xmlns="http://schemas.microsoft.com/appx/2010/blockmap" '
                     'HashMethod="http://www.w3.org/2001/04/xmlenc#sha256">'
                     + "".join(block_map) + '</BlockMap>')
    writer.add("AppxBlockMap.xml", block_map_xml.encode("utf-8"))
    extensions.add("xml")

    defaults = "".join('<Default Extension="%s" ContentType="%s" />'
                       % (ext, CONTENT_TYPES.get(ext, "application/octet-stream"))
                       for ext in sorted(extensions))
    content_types = ('<?xml version="1.0" encoding="UTF-8"?>'
                     '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                     + defaults +
                     '<Override PartName="/AppxBlockMap.xml" ContentType="application/vnd.ms-appx.blockmap+xml" />'
                     '</Types>')
    writer.add("[Content_Types].xml", content_types.encode("utf-8"))
    writer.close()
    print("Created %s (%d payload files)" % (args.out, len(payload)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
