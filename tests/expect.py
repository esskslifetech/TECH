#!/usr/bin/env python3
# tests/expect.py — compare a program's OUT lines to expected values.
# usage: expect.py <out-file> <expected...>   (quote string values in shell)
import sys

lines = [l.rstrip("\n") for l in open(sys.argv[1])]
want = list(sys.argv[2:])
ok = lines == want
if not ok:
    print("EXPECTED:")
    for l in want:
        print(" ", repr(l))
    print("GOT:")
    for l in lines:
        print(" ", repr(l))
print(sys.argv[1] + ": MATCH" if ok else sys.argv[1] + ": MISMATCH")
sys.exit(0 if ok else 1)
