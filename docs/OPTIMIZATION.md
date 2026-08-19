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

## L1 — JIT builtin runtime (`bootstrap/stage0/jit.c`) — **WORKING**

The native backend no longer stops at "pure computation with zero builtins"
(pre-L1 honest reject for every builtin except inline sqrt).  The plan's
~15 hot builtins now lower to native code with **bit-exact vm.c semantics**,
through two channels sharing one calling contract
(`f(rdi=stack, rsi=out, rdx=&outn, rcx=glob, r8=flags)`, `glob[nsym]` =
runtime table pointer):

- **shim table (`ecall_rt`)** — a SysV mini-ABI to C helpers compiled into
  the *runner* (`techbin-run`), reached indirectly through the runtime
  record (no absolute addresses in blobs, PIE-safe): buf_load/store[/f]
  generic strides, strbuf, mkstr, slice, arg, save, load, fnv1a, sys_ms,
  sys_rand.
- **inlined hot paths** — const-stride buffer ops
  (`buf_load(b, i, K)` / `buf_store[…,_f]`, K ∈ {1,2,4,8} from the plan's
  buffer-op specialization §1.3): a single bounds-checked scaled MOV for
  in-range accesses; OOB/growth tails fall into the exact C helper, so all
  vm edge semantics (negative index → 0 / store no-op, `buf<>` growth) are
  preserved.  len, abs, min/max, clamp (int), f64bits are fully inline.

Object support under the untagged operand stack: `JObj` handles mirror
vm's `Obj {len, cap, bytes}`; headers live in a fixed arena so helpers can
**validate handles without dereferencing raw ints** (preserving vm's
T_INT fallback branches in strbuf/fnv1a).  Kinds (buf vs str) ride along
so the runner prints OUT objects exactly like vm (`"text"`, `buf[…]`).
`.techbin` blobs are now v2: the native section carries per-symbol kinds +
buffer sizes and the string-constant table; arch-2/3 (cross) writers stay
v1, and v1 blobs still load (no object runtime).  Todo honesty: A64/RV64
backends keep the old honest reject for these builtins.

Four encoding/ABI bug classes were found by differential testing against
the VM and fixed (all gates byte-exact): SIB missing `REX.B` in scaled
`[r10+rax]` buffer loads; `cvtss2sd` emitted as `F2` (`cvtsd2ss`);
`cvtsi2sd` without `REX.W` (32-bit truncation of |v| ≥ 2³¹); and two
callee-saved register leaks — **rbx** at the top level (silently ate the
runner's float OUT lines) and **r9** (loop-stack base) across native fn
calls (heap garbage in `$i` on the second iteration after any call).
Plus a soundness rule: const-stride *stores* require the val operand to be
a single pure push (`PUSHI/CONST/ILOAD/GVLOAD/LDLOCAL`), else the
pc-2 "stride" can be the middle of a longer val expression — conservative
fallback to the exact helper.

Honest edges (documented behavior, vm remains the oracle):
mixed-type min/max and float clamp stay rejected (vm keeps operand tags);
set/data object globals, field/set ops, transform/make_image/kernels,
sha256, cos/sin/exp/log/pow, pow, call_fn/fn_id/interrupt/net builtins
are compile-time rejects, not silent approximations; float min/max NaN
order follows `ucomisd` (unordered sets CF) — outside corpus; `YIELD null`
prints `0` natively (untagged stack) rather than `null`.

### Measured (same machine; wall-clock of the gated runs)

| benchmark | L0 interpreter | **L1 native** | speedup vs L0 | vs pre-L0 |
|---|---|---|---|---|
| `bench_int` (122.0M dyn ops) | 0.432 s (282 M ops/s) | **0.075 s** (≈ 1.6 G dyn ops/s incl. process start) | **5.8×** | **11.6×** |
| `fbench` (float) | 0.289 s | **0.049 s** | **5.9×** | **13.0×** |

Plan's own L1 milestone "~300M ops/s": **exceeded (~5×).**  The plan's
global wall-clock target band (0.050–0.100 s) is already met on
`bench_int` at L1.

Gate: `make test-jit-builtin` — 43-line suite byte-equal to `vm` output
(buffer ops at K=1/2/4/8 incl. truncation + OOB→0 + growth, f32/f64 cvt,
scal/abs/min/max/clamp, f64bits, strbuf/slice/mkstr/fnv1a, save/load
roundtrip, args, `sys_rand` determinism, masked `sys_ms`, FUNC-with-
locals beside loops) + `tests/expect.py` locked values + bench_int/fbench
native-vs-VM byte parity.  `make bench-native` reproduces the numbers.
`make test-all` green end-to-end.

## L2 — register-based IR (`mcp/regalloc.tech`) — pending
## L3 — tiered JIT + inline caching + SIMD — pending
## L4 — super-computation offload — pending
