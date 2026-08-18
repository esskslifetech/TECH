# TECH — a language that compresses intent

**Author:** K-S (Kanishk-Soni)  
**Company:** ESS-KS Life Tech  
**Repository:** https://github.com/esskslifetech/TECH

> **TECH** is a language that doesn't rely on any other language. It has its
> own syntax, its own bytecode ISA, its own VM, and its own binary format.
> Its core idea: *every line is a compressed declaration of intent* — the
> compiler expands intent into vast computation, recognizes the patterns in
> it, eliminates what is dead, and collapses what remains into a minimal
> binary.

This repository is the **complete TECH toolchain — written in TECH itself.**

```
TECH source
  -> compiler.tech      (the compiler, written in TECH)
  -> .tbc               (TECH bytecode)
  -> vm.tech            (the VM, written in TECH)
  -> output             (interpreted by the C machine)
```

The only component that is not `.tech` is `bootstrap/stage0/vm.c` — a small
C program that interprets `.tbc`. It plays the role of the CPU: just as C
programs run on machine code, TECH programs run on this machine. The
compiler, the VM, the standard library, and every program are `.tech`.

## The toolchain

| component | what | language |
|-----------|------|----------|
| `bootstrap/stage0/compiler.c` | the seed: compiles the .tech compiler | C |
| `bootstrap/stage0/vm.c` | the machine: interprets `.tbc` (with TECHPKG self-extracting packages) | C |
| `bootstrap/stage0/jit.c` | 3-architecture native backend (x86-64 / AArch64 / RISC-V 64) | C |
| `bootstrap/stage1/compiler.tech` | the compiler | TECH |
| `bootstrap/stage1/vm.tech` | the VM | TECH |
| `bootstrap/s1/*.tech` | bootstrap test programs | TECH |
| `stdlib/*.tech` | standard library (see below) | TECH |
| `mcp/*.tech` | Super MCP compiler passes: pattern annotator, optimizer, PGO advisor, static linker | TECH |
| `nlp/*.tech` | natural-language frontend (TECH-Speak → .tech) + comment-to-code | TECH |
| `kernel/*.tech` | modular TECH OS kernel (12 modules) | TECH |
| `examples/*.tech` | programs | TECH |
| `tests/*.tech`, `tests/*.py` | verification fixtures and oracles | TECH/Python |

## Quickstart

```bash
make build      # build the C seed + machine
make demo       # compile + run examples/hello.tech through the .tech toolchain
make test       # bootstrap verification (self-compilation determinism)
make test-all   # the full evolution battery: every suite below
make native     # compile bench_int.tech to native x86-64 and run it
make kernel-test# boot the modular TECH OS kernel on the machine model
```

or by hand:

```bash
./techc compile examples/hello.tech -o build/hello.tbc
./techc run build/hello.tbc
./techc native examples/bench_int.tech -o build/bench_int.techbin   # native x86-64
./techc runbin build/bench_int.techbin                              # run native
./techc cross examples/bench_int.tech --arch 2 -o b.techbin         # AArch64 / RISC-V
./techc package examples/hello.tech -o build/hello.bin              # standalone native binary
./techc nl tests/nl_program.txt --run                               # TECH-Speak → compile → run
./techc link tests/link_demo/main.tech build/linked.tech            # multi-level static link
./techc selfcheck
```

`techc` is a thin shell wrapper: `compile` runs the .tech compiler
(`compiler.tech`) on the machine; `run` runs the .tech VM (`vm.tech`) on
the machine; `native`/`cross` JIT-compile to native code; `nl` runs the
natural-language frontend; `link` resolves nested IMPORTs; `package`
appends a `.tbc` to the C machine as a self-extracting TECHPKG binary;
`selfcheck` verifies the self-hosting chain.

## Self-hosting — deterministic and verified

The compiler compiles itself, and the result is a fixed point:

```
stage0 (C seed) -> s1 -> s2 -> s3       sha256(s1) == sha256(s2) == sha256(s3)
```

`./techc selfcheck` (or `python3 bootstrap/verify_bootstrap.py`) walks the
whole chain and checks:
1. `s1 == s2 == s3` byte-identical (deterministic self-compilation);
2. the .tech compiler reproduces the C seed's output for every S1 test;
3. the .tech VM runs every .tech-compiled test with correct output.

The C seed is only needed to bootstrap a fresh copy; thereafter TECH builds
itself.

## The language

The implemented core is the **S1 subset**: DECL, assignment (incl.
compound), FLOW with constant bounds, WHILE, IF/ELSE (incl. else-if),
FUNC/RETURN, YIELD, META, calls, indexing into `buf`/`set`, strings, and
integer/float literals — everything a compiler needs to write itself.

See `docs/LANGUAGE.md` for the language specification and `docs/FORMATS.md`
for the bytecode format.

## Core features

### Types
- Integers: `int<8|16|32|64|128|256>`
- Floats: `float<32|64|128>`
- Buffers: `buf<bytes>`, `buf<bytes, elem-type>`
- Structured data: `data<name:type, ...>`
- Units: `unit<M, L, T>` (compile-time dimensional analysis)

### Statements
- `DECL` — variable declaration
- `FLOW` — iteration with range expansion
- `MATCH` — pattern matching
- `PARALLEL FLOW` — parallel semantics
- `ASYNC` / `AWAIT` — coroutines
- `YIELD` — output values
- `META` — compiler directives

### Core Operations
- Dead-code elimination (`@elim`)
- Pattern recognition (matmul, convolution)
- Threading and atomics (S1)
- File system operations (S4)
- Raw I/O and interrupts (S2)
- Bare-metal port operations (S5)

### Standard Library
- `stdlib/mylib.tech` — core utility functions
- `stdlib/fs.tech` — WAL journaling filesystem (commit/rollback/redo)
- `stdlib/compress.tech` — LZSS metadata compression (bit-exact round-trip)
- `stdlib/patterns.tech` — pattern registry (matmul / convolution / FFT / BFS)
- `stdlib/pgo.tech` — profile-guided optimization: profiles → hot/warm/cold
- `stdlib/scheduler.tech` — deterministic static work partitioning
- `stdlib/mempool.tech` — memory pools, REGIONs, 64-byte alignment
- `stdlib/gpu.tech` — device-model GPU (alloc/copy/launch/free)
- `stdlib/numa.tech` — NUMA node-tagged addressing
- `stdlib/distributed.tech` — distributed coordination over `net_*` sockets
- `stdlib/nl_dict.tech` — TECH-Speak lexicon for the NL frontend
- Memory-mapped files, DMA, raw I/O — machine builtins (see LANGUAGE.md)

## Verification

Every claim in this repository is checked by a deterministic target:

| target | what it proves |
|--------|----------------|
| `make test` | self-hosting determinism: `s1 == s2 == s3`, .tech compiler ≡ C seed |
| `make test-bootstrap` | C machine and .tech VM emit byte-identical output; golden seed sha256 |
| `make test-cross` | identical `OUT` streams for the x86-64 / AArch64 / RISC-V JITs |
| `make test-fs` | journaling FS: uncommitted txn rolls back, committed redoes (26 checks) |
| `make test-compress` | LZSS round-trip byte-identical, embedded offsets correct |
| `make test-mcp` | Pass 2 pattern annotation + Pass 3 constant folding (byte-identical) |
| `make test-pgo` | PGO hot/warm/cold classification exact |
| `make test-nl` | TECH-Speak → .tech: 11 expected outputs exact |
| `make test-parallel` | THREAD-4 matmul ≡ sequential ≡ CALL_PATTERN (0 mismatches) |
| `make test-mempool` / `make test-gpu` | pools/alignment; device-model GPU kernel map |
| `make test-dist` | 2 real TCP nodes, merged result == closed form |
| `make test-link` | multi-level static linking: dedupe + cycle-free merge |
| `make kernel-test` | kernel boots → `KERNEL BOOT: OK`; module tamper detected + audited |
| `make test-all` | all of the above |

## Documentation

- [LANGUAGE.md](docs/LANGUAGE.md) — Language specification
- [FORMATS.md](docs/FORMATS.md) — Bytecode and binary formats
- [PIPELINE.md](docs/PIPELINE.md) — Compiler pipeline details
- [EVOLUTION.md](docs/EVOLUTION.md) — Evolution plan: module map, status matrix, machine contracts
- [BOOTSTRAP_EVOLUTION.md](docs/BOOTSTRAP_EVOLUTION.md) — C-elimination path and golden-seed chain

## The UNVM Platform (executed 2026-08)

On top of the evolution plane sits **UNVM** — the "new communication
paradigm" plan: domain intent → Intent Engine → Universal Computation
Graph (UCG) → domain engines → multi-substrate execution, with
sha256-certified results. See **docs/UNVM.md** for the full status matrix.

```
make test-unvm      # 25 suites: UCG core + lowering, UCG optimizer,
                    # certificates + interval verification, scientific/
                    # math/signal/AI/chemical/physics/bio/mech/robotics
                    # engines, quantum statevector + QAOA/VQE/BV/ring-QAOA,
                    # neuromorphic, substrate selection, edge C codegen,
                    # cross-domain + Level-3 fusion, loop-invariant hoist,
                    # intent, frontier, N-node distributed
```

| Layer | Entry points |
|-------|--------------|
| UCG (IR) | `unvm/ucg/core.tech`, `unvm/ucg/lower.tech` (UCG→TECH→CPU, bit-exact), `unvm/ucg/optimize.tech` + `unvm/ucg/fuse.tech` (Level-1/2/3 passes) |
| Trust | `unvm/verification/certificates.tech` (hash-chained certs, tamper-proof), `unvm/verification/interval.tech` (V0.2) |
| Domain engines | `unvm/engines/{scientific,math,signal,ai,chemical,physics,bio,mechanical,robotics,frontier}` |
| Quantum algorithms | `unvm/engines/quantum/{qaoa,qaoa_ring,vqe,bv}.tech` on the statevector substrate |
| Substrates | CPU/JIT (pre-existing), quantum statevector `unvm/substrates/quantum.tech`, GPU model, distributed, `select.tech` placement |
| Intent layer | `unvm/intent/math_parse.tech` (LaTeX subset), `intent/thought_patterns.tech` |

## The Evolution Platform (executed 2026-08)

The full Evolution Plan is implemented in pure `.tech` on top of this
toolchain. See **docs/EVOLUTION.md** for the phase-by-phase matrix and
**docs/BOOTSTRAP_EVOLUTION.md** for the Phase C bootstrap record.

```
make test-all        # every suite: MCP, NL, parallel, mempool, GPU,
                     # distributed, linker, FS, kernel, bootstrap
```

| Plane | Entry points |
|-------|--------------|
| Super MCP (passes, patterns, PGO, LZSS) | `mcp/`, `stdlib/patterns.tech`, `stdlib/pgo.tech`, `stdlib/compress.tech` |
| Natural language | `./techc nl program.txt --run` |
| Eliminating C | `./techc package src.tech -o app` (self-contained binary), `./techc link` |
| Super computation | `stdlib/scheduler.tech`, `mempool`, `gpu`, `numa`, `distributed` |
| Kernel | `make kernel-test` boots the modular TECH OS kernel |
