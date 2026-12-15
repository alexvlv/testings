#!/usr/bin/env python3

# GIT Rev.: $Format:%cd %cn %h %D$

import os
import sys
import struct
import zlib
import tempfile
import subprocess


def main():
    if len(sys.argv) != 2 or not os.path.isfile(sys.argv[1]):
        print(f"Usage: {sys.argv[0]} <environment-dump>", file=sys.stderr)
        return 1

    image = os.path.realpath(sys.argv[1])

    with open(image, "rb") as f:
        data = f.read()

    if len(data) < 0x1000:
        print("Image too small", file=sys.stderr)
        return 1

    stored_crc = struct.unpack_from("<I", data)[0]
    matches = [
        size for size in range(0x1000, len(data) + 1, 0x1000)
        if zlib.crc32(data[4:size]) == stored_crc
    ]

    if len(matches) != 1:
        print(f"CRC size detection failed: {matches}", file=sys.stderr)
        return 1

    size = matches[0]
    print(f"Detected environment size: 0x{size:x}")

    with tempfile.NamedTemporaryFile(mode="w") as cfg:
        cfg.write(f"{image} 0x000000 0x{size:x}\n")
        cfg.flush()
        return subprocess.call(["fw_printenv", "-c", cfg.name])


if __name__ == "__main__":
    sys.exit(main())
