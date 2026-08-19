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

## L2 — register-based IR (`mcp/regalloc.tech`) — WORKING

**.tech → .tbc → regalloc.tec (new) → reg-IR → jit.c → native**, exactly the
plan's pipeline: `mcp/regalloc.tech` (MCP Pass 4, pure .tech, runs on the C
vm) decodes a `.tbc`, converts the stack code of eligible programs into a
3-address register IR (16-byte records `{op,d,a,b,aux,imm}` — `R1=R2+R3`),
runs liveness + classic linear-scan register allocation, and emits the
binary `.tec`.  `bootstrap/stage0/jit.c techbin-reg <in.tec> <out.techbin>`
emits x86-64 honoring the physical map (values live in registers homes +
spill slots — there is no operand stack at all).  `tests/regalloc_sim.tech`
is the .tec reference interpreter: `.tbc → vm` vs `.tec → sim` is the L2
semantic certificate.

### 2.1  stack code → 3-address IR
A virtual eval-stack walk maps each stack op to registers: `PUSHI/CONST` →
`LI`, arith → `d=a⊕b`, `DUP/OVER` → register aliasing (zero records),
`SWAP/ROT/NIP/DROP` → virtual-stack renaming (zero records), loads/stores
control flow → structured label records.  Soundness is proved statically
before a single record is trusted: the virtual stack must be empty at every
label and after every control op — the program is rejected otherwise.  That
assertion (plus unique-VR SSA for expression temporaries) is what makes the
linear-order liveness exact; the standard **interval-extension rule for
backward edges** is then applied so preheader values (pins, hoisted
constants) stay live across loop iterations.

### 2.2  linear-scan over the honest 14-GPR SysV envelope
7 allocatable homes (`rbx, r10, r11, r12, r13, r14, r15`) + reserved
constraint registers (`rax/rdx` idiv & OUT scratch, `rcx` shift-count and
glob-pointer reload, `r9` loop-cell stack) — the plan's "14 GPRs, 3–4
reserved" (here 7 reserved incl. the ABI save slots).  Poletto linear scan
with spill-to-C-frame (spill farthest interval), plus a bounded coalescing
preference: a def-by-MOV from a pinned VR takes the pin's home so the move
deletes itself.  `MOV` coalesce, zero-guarded `idiv/mod` (vm semantics:
`x/0 == x%0 == 0`), `shl/shr/sar/rol` via `cl`.

**Register promotion (loop pipelining):** for non-overlapping regions with
single entry/exit loci (proved by pred/exit scans), hot numeric global
addresses are *pinned* to a home for the whole region: one `GVL` in the
preheader, register-only traffic inside, one `GVS` per exit edge.  Loop-
invariant `LI` records are hoisted to the preheader (always safe — `LI`
has no inputs; dead trips just write a dead register).  `bench_int`'s
`WHILE` pins `N,s,i` (spilled to slots 0–2 — 6 live > 7 homes, the scan
chooses) and hoists `7, 100003, 31`; the FLOW pins `t` and hoists `977`.

### 2.3  elimination — MEASURED: **42.6% fewer dynamic instructions**
Dynamic instruction counts for `examples/bench_int.tech` (whitespace-exact,
same input):  **122,000,019** `.tbc` stack instructions (vm profiler with
`-DTECH_NOFUSE` — the architectural stream L0 started from) →
**70,000,029** executed reg-IR records (`tests/regalloc_sim.tech` counter,
locked in the gate).  **42.6% fewer — inside the plan's 30–50% band, hit.**
Honest note: the L0 interpreter's *fused* stream retires 64,000,014 fused
instructions, i.e. the record count is 9.4% *above* L0-fusion's count;
records are not dispatches — at equal count the register machine is simply
much cheaper per record (no dispatch, no memory operand-stack), which shows
in time: **0.020 s** vs 0.432 s interp / 0.075 s L1 (below, 2.5).

### 2.4  loop strength-reduction / unroll — PARTIAL (honest)
Implemented in the pass: `±1` folding to `INC/DEC` (patterns found in
corpus loops), loop-invariant LI hoisting, register promotion (pins).
NOT implemented (deferred, listed here per plan honesty): trip-count
division unrolling of the record stream — residual-trip handling rewrites
label streams; tracked as future work.  The pass reports eligibility,
static counts, modeled FLOW dynamic counts, pin/hoist/fold stats.

### Certificates + gates (`make test-regalloc`)
Byte-equal `vm` vs `sim` vs `techbin-reg native` OUT on: `tests/regalloc_sum`
(pinned sums), `tests/regalloc_loops` (loop+cond, idiv/mod/shifts/land),
`tests/regalloc_stack` (straight-line arith battery incl. negative
sar/shr/trunc), `tests/shuffle_prog.tbc` — **hand-assembled** by
`tests/mk_shuffle_tbc.tech` covering the ops the source compiler never
emits (DUP/SWAP/ROT/OVER/NIP/DROP aliasing = zero records, ROTL(25),
well-formed nested loops with `ILOAD` depth 0/1) — the direct 2.3
certificate.  Ineligibility is reported, never guessed (fbench →
`"float-op"`, jit_builtins → `"has-call"`); the vm/L1 paths stay the
fallback.  bench_int goes end-to-end: parity + elimination stat in-band.

### Measured (same machine; wall-clock, gated runs)

| benchmark | interp (L0) | L1 native stack-JIT | **L2 register-IR native** |
|---|---|---|---|
| `bench_int` (122.0M dyn .tbc ops → 70.0M records) | 0.432 s | 0.075 s | **0.020 s** |

= **21.7× vs interp**, **3.75× vs L1**; ≈ **6.1G .tbc-ops/s equivalent**,
≈ 3.5G records/s native.  Source of the extra win over L1: no instruction
dispatch, globals pinned in registers, zero operand-stack memory traffic
(the plan's 400–700 M ops/s L2 milestone is exceeded ~10×–20×).

### Honest edges
v1 eligibility is deliberately narrow: int-scalar call-free top-level code
(no functions/builtins/locals/floats/objects).  Everything else falls back
to vm/L1, reported with a reason — the pipeline never approximates.  Nested
`FLOW`-in-source compiles to degenerate loop cells in the *current*
compiler (pre-existing, untouched — L2 reproduces the vm's exact behavior,
never "fixes" codegen); well-formed nesting is certified via the
hand-assembled `.tbc`.  A64/RV64 `techbin-reg` writers are future work
(x86-64 only, the `.tec` homes table is arch-tagged so other backends
reject cleanly by table mismatch).

## L3 — tiered JIT + inline caching + SIMD — pending
## L4 — super-computation offload — pending
