                                      
#!/usr/bin/env python3
import ctypes as C
import os
import sys

DEV = sys.argv[1] if len(sys.argv) > 1 else "/dev/video10"
UNIT = 3
IOCTL = 0xc0107521

class Query(C.Structure):
    _fields_ = [
        ("unit", C.c_uint8),
        ("selector", C.c_uint8),
        ("query", C.c_uint8),
        ("size", C.c_uint16),
        ("data", C.POINTER(C.c_uint8)),
    ]

libc = C.CDLL(None, use_errno=True)
fd = os.open(DEV, os.O_RDWR)

def request(sel, req, size):
    buf = (C.c_uint8 * size)()
    q = Query(UNIT, sel, req, size, buf)
    if libc.ioctl(fd, IOCTL, C.byref(q)) < 0:
        return None
    return bytes(buf)

try:
    for sel in range(1, 33):
        info = request(sel, 0x86, 1)
        if info is None:
            continue

        flags = info[0]
        if not flags:
            continue

        length = request(sel, 0x85, 2) if flags & 1 else None
        size = int.from_bytes(length, "little") if length else 0

        print(f"Selector {sel:2}: INFO=0x{flags:02x}", end="")
        if size:
            print(f" LEN={size}", end="")
        else:
            print(" LEN=?", end="")
        print()

        if flags & 1 and 0 < size <= 64:
            value = request(sel, 0x81, size)
            print("  CUR:", value.hex(" ") if value else "ERROR")
finally:
    os.close(fd)

