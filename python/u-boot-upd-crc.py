#!/usr/bin/env python3

# GIT Rev.: $Format:%cd %cn %h %D$

import sys
import struct
import zlib


def main():
    if len(sys.argv) not in (2, 3):
        print(f"Usage: {sys.argv[0]} <environment-dump> [env-size]", file=sys.stderr)
        return 1

    image = sys.argv[1]
    size = int(sys.argv[2], 0) if len(sys.argv) == 3 else 0x20000

    if size < 4:
        print("Invalid environment size", file=sys.stderr)
        return 1

    try:
        with open(image, "r+b") as f:
            data = f.read(size)

            if len(data) != size:
                print(f"Image too small: {len(data):#x} < {size:#x}", file=sys.stderr)
                return 1

            old_crc = struct.unpack_from("<I", data)[0]
            new_crc = zlib.crc32(data[4:])

            f.seek(0)
            f.write(struct.pack("<I", new_crc))

    except OSError as e:
        print(e, file=sys.stderr)
        return 1

    print(f"Environment size: {size:#x}")
    print(f"CRC32: {old_crc:08x} -> {new_crc:08x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
