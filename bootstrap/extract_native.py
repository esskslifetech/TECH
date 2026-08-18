#!/usr/bin/env python3
"""extract_native.py — pull the native section out of a .techbin.

Used by the `make os` target: the TECH OS kernel image embeds the JIT
compiled blob, so we extract [glob-count u64][x86-64 code] and objcopy
it into the kernel as a binary object.

Build helper (same category as verify_bootstrap.py), not part of the
language toolchain.
"""
import struct
import sys


def main():
    if len(sys.argv) != 3:
        print("usage: extract_native.py <in.techbin> <out.native>", file=sys.stderr)
        return 1
    data = open(sys.argv[1], "rb").read()
    p = 32  # skip "TECHBIN\0" + 24-byte header
    meta_n = struct.unpack_from("<Q", data, p)[0]
    p += 8 + meta_n
    tbc_n = struct.unpack_from("<Q", data, p)[0]
    p += 8 + tbc_n
    nat_n = struct.unpack_from("<Q", data, p)[0]
    p += 8
    open(sys.argv[2], "wb").write(data[p:p + nat_n])
    print(f"extracted {nat_n} bytes of native code to {sys.argv[2]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
