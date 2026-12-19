#!/usr/bin/env python3
"""Validates an .appx with the Windows APPX packaging API (IAppxFactory, the API MakeAppx is built on).

Opening the package validates the ZIP layout, AppxBlockMap.xml and AppxManifest.xml (schema);
reading every payload file fully validates the SHA-256 block hashes.

Usage: checkappx.py package.appx
"""

import ctypes
import sys
import uuid
from ctypes import wintypes

ole32 = ctypes.OleDLL("ole32")
shlwapi = ctypes.OleDLL("shlwapi")

CLSID_AppxFactory = uuid.UUID("5842a140-ff9f-4166-8f5c-62f5b7b0c781")
IID_IAppxFactory = uuid.UUID("beb94909-e451-438b-b5a7-d79e767b75d8")


class GUID(ctypes.Structure):
    _fields_ = [("bytes", ctypes.c_ubyte * 16)]

    @classmethod
    def of(cls, u):
        g = cls()
        ctypes.memmove(g.bytes, u.bytes_le, 16)
        return g


def method(ptr, index, *argtypes):
    """Returns a callable for vtable slot `index` of COM object `ptr`."""
    vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    proto = ctypes.WINFUNCTYPE(ctypes.HRESULT, ctypes.c_void_p, *argtypes)
    fn = proto(vtbl[index])
    return lambda *args: fn(ptr, *args)


def release(ptr):
    if ptr:
        vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
        ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtbl[2])(ptr)


def read_stream(stream):
    total = 0
    buf = ctypes.create_string_buffer(65536)
    read = wintypes.ULONG()
    while True:
        method(stream, 3, ctypes.c_void_p, wintypes.ULONG, ctypes.POINTER(wintypes.ULONG))(
            buf, len(buf), ctypes.byref(read))
        if read.value == 0:
            return total
        total += read.value


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    ole32.CoInitializeEx(None, 0)

    factory = ctypes.c_void_p()
    ole32.CoCreateInstance(ctypes.byref(GUID.of(CLSID_AppxFactory)), None, 1,
                           ctypes.byref(GUID.of(IID_IAppxFactory)), ctypes.byref(factory))

    stream = ctypes.c_void_p()
    # STGM_READ | STGM_SHARE_DENY_WRITE
    shlwapi.SHCreateStreamOnFileEx(ctypes.c_wchar_p(sys.argv[1]), 0x20, 0, False, None, ctypes.byref(stream))

    reader = ctypes.c_void_p()
    try:
        # IAppxFactory::CreatePackageReader
        method(factory, 4, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p))(stream, ctypes.byref(reader))
    except OSError as e:
        print("INVALID package: %s" % e)
        return 1
    print("Package opened: ZIP, blockmap and manifest are valid")

    files = ctypes.c_void_p()
    method(reader, 6, ctypes.POINTER(ctypes.c_void_p))(ctypes.byref(files))  # GetPayloadFiles
    has = wintypes.BOOL()
    count = 0
    while True:
        method(files, 4, ctypes.POINTER(wintypes.BOOL))(ctypes.byref(has))  # GetHasCurrent
        if not has.value:
            break
        f = ctypes.c_void_p()
        method(files, 3, ctypes.POINTER(ctypes.c_void_p))(ctypes.byref(f))  # GetCurrent
        name = ctypes.c_wchar_p()
        method(f, 5, ctypes.POINTER(ctypes.c_wchar_p))(ctypes.byref(name))  # GetName
        s = ctypes.c_void_p()
        method(f, 7, ctypes.POINTER(ctypes.c_void_p))(ctypes.byref(s))  # GetStream
        try:
            size = read_stream(s)
        except OSError as e:
            print("  %-30s INVALID (%s)" % (name.value, e))
            return 1
        print("  %-30s %8d bytes, hashes OK" % (name.value, size))
        count += 1
        release(s)
        release(f)
        method(files, 5, ctypes.POINTER(wintypes.BOOL))(ctypes.byref(has))  # MoveNext
    print("OK: %d payload files" % count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
