# TECH Code Generation Optimization Plan — Execution Status

Target of the plan: **500–1000 M operations/second at 0.050–0.100 s
wall-clock**, reached in layers L0–L4.  This document records what each
layer actually did, its measured numbers, and its honest status.
Everything is verified by deterministic targets:

```
make op-profile        # the profiling data L0's fused ops were chosen from
make bench-interp      # L0 gate: interpreter wall-clock
make bench-native      # L1 gate: JIT native wall-clock
make test-jit-builtin  # L1 gate: JIT builtin runtime, byte-exact vs vm
make test-regalloc     # L2 gate: register-IR certificates
make bench-tiered      # L3 gate: tiered/inline-cache/SIMD wall-clock
make bench-all         # the full harness comparison table
make test-all          # the repo-wide regression battery (must stay green)
```

Status legend: **WORKING** (machine-verified here), **PARTIAL** (real but
bounded slice), **BLOCKED-GAP** (needs hardware/toolchains absent here).

## L0 — interpreter fast path (`bootstrap/stage0/vm.c`) — **WORKING**

Four cooperating pieces, all invisible to the `.tbc` file format, the
compiler, and the JIT (fusion is an in-memory, load-time transform):

1. **0.1/0.2 computed-goto + direct threading.** `run()` dispatches
   through `co_th[i] = &&label_of(co_op[i])`, built once on first entry;
   the main thread always enters `run()` before any `THREAD` body can
   exist, so the lazy build is race-free.  Non-GNU compilers keep the
   original `switch` (`-DTECH_SWITCH_ONLY` forces the reference path).
2. **Registerized operand stack.** Inside `run()`, sp/base/capacity live
   in locals (`FPUSH`/`FPOP`); helpers that work through `VMState`
   (builtins, CALL, patterns, THREAD, OUT) are bracketed by
   `SYNC_SP`/`LOAD_SP`.
3. **0.3 superinstructions (profile-driven).** `make op-profile`
   instruments a `-DTECH_PROFILE` build; the fused set was chosen from
   ~205M dynamic ops over the repo corpus.  Top measured pairs:
   `GVLOAD→GVLOAD` 21.25M, `add→GVSTORE` 18.2M, `GVSTORE→GVLOAD` 16.1M,
   `GVLOAD→CONST` 13.0M, `GVLOAD→PUSHI` 12.1M, `JZ→GVLOAD` 9.1M,
   `CONST→mod` 8.0M, `PUSHI→add` 7.2M, `lt→JZ` 7.13M, …
   Families 73–85 fused at load time by `fuse_code()`:
   `PUSHI/CONSTi/GVLOAD/LDLOCAL/ILOAD + ARITH` (73–77), `ARITH+ARITH`
   (79), `CMP+JZ/JNZ` (80), `ARITH+GVSTORE` (81), `GVLOAD+LOAD` (82),
   `GVSTORE+LOAD/JMP/LOOP` (83), `JZ/JNZ+LOAD` (84/85).
   Safety invariants (machine-enforced): a pair fuses only when the
   member is **not** a jump target, call entry, return address, or
   thread-body entry (`prot[]` marks all of them); leaders/members are
   whitelisted pure ops, so ops 61–72 (threads/atomics/peek/poke) are
   never absorbed and `thread_fork_join`'s opcode scan is unaffected;
   instruction addresses never move (the fused op at `i` performs both
   operations and skips `i+1`).  `-DTECH_NOFUSE` disables fusion
   entirely.  Hot dyadic ops get int fast paths that are case-for-case
   identical to `arith()`.

### Measured (this machine, GCC 14.2, mean of the target's own runs)

| benchmark | pre-L0 (switch, -O2) | L0 (CG+fusion, **-O3**) | speedup |
|---|---|---|---|
| `bench_int` (122.0M dyn ops) | 0.870 s → 140 M ops/s | **0.432 s → 282 M ops/s** | **2.01×** |
| `fbench` (float-heavy) | 0.636 s | **0.289 s** | **2.20×** |

The `-O2 → -O3` flag change for the tracked `vm` binary is part of L0
(it restructures the big dispatch function); `stage0`/`techbin` stay -O2.
Fusion sites: bench_int 17, fbench 18, matmul 46 — small programs, but
the fused sites are exactly the hot loops (dynamic pair coverage above).
Plan's own L0 milestone "~100M simple ops/s": **exceeded (282 M/s)**.

Verification: corpus outputs byte-identical (`bench_int, fbench, matmul,
parallel_matmul, data_test, callfn_test, io_test, match_test, …`),
`make test-all` green end-to-end (self-host determinism, bootstrap
equivalence, kernel, UNVM 25 suites), both escape hatches
(`-DTECH_SWITCH_ONLY`, `-DTECH_NOFUSE`) byte-exact on the corpus.

## L1 — JIT builtin runtime (`bootstrap/stage0/jit.c`) — pending
## L2 — register-based IR (`mcp/regalloc.tech`) — pending
## L3 — tiered JIT + inline caching + SIMD — pending
## L4 — super-computation offload — pending
