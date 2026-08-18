# TECH Evolution Plan — Execution Status

This document maps every phase of the Evolution Plan to the modules that
implement it, the command that verifies it, and its measured status.
Everything here runs on the repo's real toolchain (self-hosting compiler,
`.tech` VM, C machine, 3-arch JIT). Verify everything at once:

```
make test-all
```

## Status legend

- **WORKING** — implemented in pure .tech and verified by a deterministic
  test in this repository.
- **MODELED** — implemented against the machine's documented device
  models (fake RAM / fake ports / DMA / loopback NIC / device model GPU):
  same code path and API as hardware, deterministic and machine-verified,
  the repo's own convention for peek/poke/ports.
- **BLOCKED-GAP** — real work item identified and bounded; see
  `docs/BOOTSTRAP_EVOLUTION.md` for the exact missing machine support.

## Machine contracts discovered during execution

These are now encoded in the modules and documented for all future work:

1. **Void builtins are statements.** `save`, `print`, `poke`, `port_out`,
   `buf_store`, `set_store`, `field_store`, `buf_store_f`, `lock`,
   `unlock`, `fence` push no value — using them in an expression silently
   miscompiles (stack underflow). Discovered by a `save()`/`load()` heap
   corruption; root-caused via `is_void_builtin` in `compiler.tech`.
2. **Typed buffers must be globals.** `DECL b : buf<N, int<64>>` inside a
   function crashes the machine; untyped `buf<>` locals are fine.
3. **Parameter element-type decides stride.** A `buf<>` parameter reads
   byte-wise even when passed a `buf<N, int<64>>`; declare the parameter's
   element type to preserve element indexing (the size `N` is not checked).
4. **FLOW metavariables count from 0.** `FLOW ...[a..b]` executes `b-a`
   iterations with `$i` starting at **0** (v1 constant-bounds expansion);
   the NL compiler compensates with `($i + a)` when `a != 0`. Edge: an
   empty range `[a..a]` currently executes once (do-while codegen).
5. **Integer `/` yields float**, `////` is integer floor division, `%` is
   C-style truncating remainder. The optimizer therefore never folds `/`.
6. **Atomics/locks address a dedicated low slot space (0..4095)**, not the
   variable space (globals start at 4096). Read back with
   `atomic_add(slot, 0)` / `atomic_cas(slot, 0, 0)`.
7. **IMPORT is single-level** (the compiler splices only the main file's
   imports). Multi-level linking is `mcp/link.tech`'s job.
8. **JIT supports pure computation only.** No builtins are emitted by any
   arch backend (measured error: `builtin 28 unsupported at instr 1`).
9. **OUT stream prints at exit**; strings print quoted. `print` appends to
   a separate buffer stream — use YIELD for program output.
10. **Single-pass compilation**: functions must be defined before use;
    recursion cycles need `call_fn(fn_id("name"), x)` trampolines.

---

## Phase M — Super MCP (meta compilation pipeline)

| Plan item | Module | Verify | Status |
|-----------|--------|--------|--------|
| M1 multi-pass pipeline (passes as standalone .tech programs with defined I/O contracts) | `mcp/pass2_patterns.tech` (Pass 2), `mcp/pass3_optimize.tech` (Pass 3), `stdlib/compress.tech` (Pass 5); Passes 0/1/4 remain the proven monolithic `compiler.tech` (macro expansion, lex/parse/type-check=units, emission) | `make test-mcp` | **WORKING** |
| M1 Pass 3 constant folding + propagation (DCE delegated to the compiler's existing `@elim`) | `mcp/pass3_optimize.tech` | output byte-identical to unoptimized (`cmp` in `test-mcp`) | **WORKING** |
| M1 Pass 5 LZSS metadata compression | `stdlib/compress.tech` | `make test-compress` (5212→947 bytes, byte-identical round-trip incl. embedded-offset decompress) | **WORKING** |
| M2 extensible pattern registry, pure-.tech patterns | `stdlib/patterns.tech` (built-ins matmul/convolution/spectral_fft/graph_bfs + `pattern_load` file registry) | `make test-mcp` (Pass 2 rediscovers unannotated matmul & FILTER conv; re-annotated source compiles to identical output) | **WORKING** |
| M2 `META @register_pattern` surface | registry via file or `pattern_register` in .tech source | same | **WORKING** |
| M3 PGO counters + `.tpgo` + advisory consumption | `stdlib/pgo.tech`, `examples/pgo_demo.tech`, `mcp/pgo_advise.tech` | `make test-pgo` (slots 100000/5000/10 → hot/warm/cold classes exact) | **WORKING** |
| M3 compiler consumption of `.tpgo` (in-Pass decision changes) | advisory emits directives; automating directive *injection* into Pass 2 input is the bounded next step | — | partial (instrumentation+guidance WORKING) |
| M1 loop fusion | — | — | not implemented (DVE documented) |

## Phase N — natural language interface

| Plan item | Module | Verify | Status |
|-----------|--------|--------|--------|
| N1 intent compiler frontend (NL → stock AST/source → unchanged pipeline) | `nlp/nl_engine.tech`, `nlp/nl_parse.tech`, `stdlib/nl_dict.tech` | `make test-nl`: 11 emitted values exact incl. units + loop semantics | **WORKING** |
| N2 TECH-Speak grammar — every phrase of the plan's table | declare/for-each/parallel/async/define-units + print/set/add/while/call/function/note | `make test-nl` | **WORKING** |
| N3 comment-to-code expansion | `nlp/comment_expand.tech` | `make test-nl` ("# add 5 to acc" → `acc = acc + ((5))`, prose untouched) | **WORKING** |
| N1 unit*dimensional* NL ("define force as mass times acceleration") | `nl_unit_find` + auto-decl of unit quantities | generated `DECL force : unit<1, 1, -2> = mass * acceleration` compiles (compiler's `unit<M,L,T>` checks it) | **WORKING** |

The NL layer is a deterministic CFG (per the plan: "a grammar, not an AI
model") — every sentence either parses exactly or is reported as
`# NLERROR line N`.

## Phase C — eliminating C

See `docs/BOOTSTRAP_EVOLUTION.md` for the full record.

| Plan item | Module | Verify | Status |
|-----------|--------|--------|--------|
| C1.1/C1.3 bootstrapper in .tech + determinism vs vm.c | `bootstrap/stage1/vm.tech` (pre-existing) + golden harness | `make test-bootstrap` (corpus outputs byte-identical on both machines) | **WORKING** |
| C1.2 JIT the bootstrapper | needs jit.c builtin runtime (measured gap: 0 builtins supported) | — | **BLOCKED-GAP** |
| C2 goldens + fixed point | `build/golden/s1.tbc*` | `make test-bootstrap` | **WORKING** |
| C3 direct-to-binary | TECHPKG self-contained executable (`vm.c` trailer support) | `./techc package examples/hello.tech -o build/hello.bin && ./build/hello.bin` | **WORKING** (container form; raw-AST ELF emission is future work) |
| C4 linker | `mcp/link.tech` | `make test-link` (dedupe + cycle detection + correct order) | **WORKING** |

## Phase S — super computation

| Plan item | Module | Verify | Status |
|-----------|--------|--------|--------|
| S1 parallel determinism (THREAD == sequential, byte-exact) | `stdlib/scheduler.tech`, `examples/parallel_matmul.tech` | `make test-parallel` (0 mismatches, sum 2093264; also equals CALL_PATTERN execution) | **WORKING** |
| S1 automatic parallelism promotion (compiler入) | scheduler partitioning + `@parallel_threshold` advisory via pgo | — | partial (runtime+advisory WORKING; compiler auto-promotion future) |
| S2.1 GPU target (host API + device engine) | `stdlib/gpu.tech` | `make test-gpu` (1024-element kernel map exact, slot reuse) | **WORKING (MODELED engine)** |
| S2.2 FPGA/Verilog emission | — | — | not implemented |
| S3 distributed computation (jobs over TCP, disjoint partitions, ordered merge) | `stdlib/distributed.tech`, `examples/dist_node.tech`, `tests/dist_coordinator.py` | `make test-dist` (6 chunks × 2 nodes; merged 290320 == closed form; per-chunk verified) | **WORKING** |
| S3 `BARRIER` primitive | spinlock over atomic slots usable now; named builtin future | — | partial |
| S4 memory model: pools, regions, alignment, NUMA | `stdlib/mempool.tech`, `stdlib/numa.tech` | `make test-mempool`, `make test-gpu` (NUMA) | **WORKING** |

## Phase K — non-breakable, super-customizable kernel

| Plan item | Module | Verify | Status |
|-----------|--------|--------|--------|
| K1 modular kernel + manifest + `@module` metadata | `kernel/` mm, core, uart, vga, kbd, disk, net, syscalls, audit, manifest, fs (via stdlib), shell, `config/boot.tech` | `make kernel-test` | **WORKING (MODELED devices)** |
| K1 boot path power-on→shell (plan K5 stages 1–8) | `kernel/kernel_main.tech` | boot log in `build/out_kernel.txt` | **WORKING** |
| K2 fault isolation + watchdog + checkpoint/rollback + hot-reload | `kernel/core.tech` (`kr_spawn/kr_run/KR_FAULT/kr_checkpoint/kr_rollback/kr_reload`) | `faults-isolated: 1`, `rollback-ok: 1`, corrupt-table auto-rollback in dispatch | **WORKING** |
| K2 failing module is disabled, never fatal | boot report: `KERNEL BOOT: DEGRADED` path + per-module 0/1 | exercised in tamper test (11/12 verified, boot continued) | **WORKING** |
| K3 extensible syscall table + user registration | `kernel/syscalls.tech` (`register_syscall(42, …)` live demo) | `make kernel-test` | **WORKING** |
| K3 config-as-.tech (type-checked) | `kernel/config/boot.tech` | compiled into kernel | **WORKING** |
| K3 plugin system | link-time .tech plugins registering syscalls (runtime source-compile requires the compiler on-kernel — needs Phase C1.2) | documented | partial |
| K4 capabilities + integrity + audit | `kernel/syscalls.tech` caps, `kernel/manifest.tech` sha256 trust table, `kernel/audit.tech` hash chain | `syscall-after-revoke: -1`; tampered module hash rejected; `audit-chain-verify: 1` | **WORKING** |
| K4 per-process page-table isolation | mm provides frames; page-table programming is metal-only | — | **MODELED** frames; isolation tables future |
| K5 QEMU/metal boot | `bootstrap/stage0/oskernel.S` + JIT blob path pre-exists; QEMU absent in this environment | `make kernel-image qemu` guarded | environment-blocked (targets present) |
| K6 build via techc only (after C) | Makefile targets use `techc` for all .tech artifacts | `make kernel` | **WORKING** |

## Verification command matrix (plan: Verification Strategy)

| Plan test | Command | Result |
|-----------|---------|--------|
| Self-compilation determinism s1==s2==s3 | `make test` | PASS |
| Bootstrapper equivalence | `make test-bootstrap` | PASS (byte-identical machine outputs) |
| Kernel self-tests | `make kernel-test` | PASS (`KERNEL BOOT: OK`) |
| NL round-trip | `make test-nl` | PASS |
| Parallel determinism | `make test-parallel` | PASS |
| Cross-arch identity | `make test-cross` | builds arch2/arch3 blobs (qemu absent: byte-exec is machine-verified on x86-64) |
| Fault recovery | `make kernel-test` + `make test-fs` (rollback/redo exact) | PASS |

## Deliberate v1 exclusions (honest register)

- CUDA/SPIR-V/Verilog *emission* (GPU engine = device model only).
- Compiler-internal auto-parallel promotion (runtime + advisory exist).
- Loop fusion pass; runtime .tech source plugin compilation on-kernel.
- Real-hardware boot (no QEMU/nasm/cross-compilers in this environment —
  targets are present and guarded; the kernel is fully exercised through
  the machine models).
