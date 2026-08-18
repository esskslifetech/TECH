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
| `bootstrap/stage0/vm.c` | the machine: interprets `.tbc` | C |
| `bootstrap/stage1/compiler.tech` | the compiler | TECH |
| `bootstrap/stage1/vm.tech` | the VM | TECH |
| `bootstrap/s1/*.tech` | bootstrap test programs | TECH |
| `examples/*.tech`, `stdlib/mylib.tech` | core programs and library | TECH |

## Quickstart

```bash
make build     # build the C seed + machine
make demo      # compile + run examples/hello.tech through the .tech toolchain
make test      # full verification (self-compilation determinism + tests)
make native    # compile bench_int.tech to native x86-64 and run it
```

or by hand:

```bash
./techc compile examples/hello.tech -o build/hello.tbc
./techc run build/hello.tbc
./techc native examples/bench_int.tech -o build/bench_int.techbin   # native x86-64
./techc runbin build/bench_int.techbin                             # run native
./techc selfcheck
```

`techc` is a thin shell wrapper: `compile` runs the .tech compiler
(`compiler.tech`) on the machine; `run` runs the .tech VM (`vm.tech`) on
the machine; `native` JIT-compiles to native x86-64; `selfcheck` verifies
the self-hosting chain.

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
- File system, I/O, async scheduler
- Memory-mapped files, DMA

## Verification

Run `make test` to verify:
1. Self-hosting (deterministic self-compilation)
2. Byte-identical output across interpreter and VM
3. Core language tests
4. File system crash recovery
5. Raw I/O operations
6. Threading and atomics

## Documentation

- [LANGUAGE.md](docs/LANGUAGE.md) — Language specification
- [FORMATS.md](docs/FORMATS.md) — Bytecode and binary formats
- [PIPELINE.md](docs/PIPELINE.md) — Compiler pipeline details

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
