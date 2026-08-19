#!/usr/bin/env python3
"""bench-all table formatter: joins the stock and tiered bench_all runs.

usage: bench_table.py <stock.out> <tiered.out>
Assert-fails if any phase checksum differs between the two engines.
"""
import sys

NAMES = ["bench_int", "bench_float", "bench_buf", "bench_call",
         "bench_pattern", "bench_parallel"]

def main():
    stock = open(sys.argv[1]).read().split()
    tier = open(sys.argv[2]).read().split()
    if len(stock) < 24 or len(tier) < 24:
        print("bench_table: truncated run", file=sys.stderr)
        sys.exit(1)
    print(f"  {'bench':18s} {'interp ms':>10s} {'tiered ms':>10s} {'speedup':>8s}   tiered rate    checksum")
    for i, n in enumerate(NAMES):
        o = 4 * i
        lbl = tier[o].strip('"')
        assert lbl == n, (lbl, n)
        ms0 = float(stock[o + 1]); ms1 = float(tier[o + 1])
        assert stock[o + 3] == tier[o + 3], (n, stock[o + 3], tier[o + 3])
        print(f"  {n:18s} {ms0:10.0f} {ms1:10.0f} {ms0 / ms1:7.2f}x   {tier[o + 2]:>12s}    {tier[o + 3]}")
    print("-- per-phase checksums interp == tiered verified --")

if __name__ == "__main__":
    main()
