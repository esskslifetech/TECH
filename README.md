# TECH — a language that compresses intent

**Author:** K-S (Kanishk-Soni)  
**Company:** ESS-KS Life Tech  
**Repository:** https://github.com/esskslifetech/TECH

> **TECH** is a language built around compressed intent: a small source program
> expands into computation, the compiler recognizes patterns, eliminates dead
> work, and collapses the result into deterministic bytecode or native output.

This repository contains the TECH language, bytecode format, self-hosting
compiler, VM, JIT experiments, standard library, kernel experiments, UNVM
research modules, and the new ecosystem tooling scaffold.

## Current status

TECH is self-hosting above a small stage0 layer:

```text
TECH source
  -> bootstrap/stage1/compiler.tech      # compiler written in TECH
  -> .tbc                                # TECH bytecode
  -> bootstrap/stage1/vm.tech            # VM written in TECH
  -> output                              # executed by the stage0 machine today
```

The current cold-start layer remains in `bootstrap/stage0/`:

| component | current role | transition path |
|---|---|---|
| `compiler.c` | C seed compiler used to create the first `s1.tbc` | replaced by the golden `.tbc` fixed-point chain |
| `vm.c` | current host machine that executes `.tbc` and provides host services | replaced by `bootstrap/stage1/runtime.tech` plus `stdlib/syscall.tech` |
| `jit.c` | current native backend for x86-64, AArch64, and RISC-V 64 | replaced by `bootstrap/stage1/jit.tech` and `emit_*.tech` |

The pure TECH replacement structure now exists, but full deletion of the C layer
is intentionally gated on syscall lowering and fixed-point verification. See
`docs/PURITY_STATUS.md`.

## Repository map

| path | purpose |
|---|---|
| `bootstrap/stage1/compiler.tech` | self-hosted compiler |
| `bootstrap/stage1/vm.tech` | TECH VM/interpreter written in TECH |
| `bootstrap/stage1/runtime.tech` | pure runtime landing zone for replacing `vm.c` |
| `bootstrap/stage1/jit.tech` | pure JIT coordinator landing zone |
| `bootstrap/stage1/emit_x86.tech` | x86-64 machine-code emitter seed |
| `bootstrap/stage1/emit_aarch64.tech` | AArch64 emitter seed |
| `bootstrap/stage1/emit_riscv.tech` | RISC-V 64 emitter seed |
| `bootstrap/stage1/build.tech` | `tech build` implementation core |
| `bootstrap/stage1/install.tech` | package-manager implementation core |
| `bootstrap/stage1/registry.tech` | package-registry server core |
| `bootstrap/stage1/debugger.tech` | instrumented debugger/runtime core |
| `stdlib/` | deterministic TECH standard library modules |
| `mcp/` | compiler passes: linker, pattern annotator, optimizer, PGO, regalloc |
| `nlp/` | TECH-Speak natural-language frontend and comment expansion |
| `kernel/` | modular TECH OS-kernel experiment |
| `unvm/` | universal VM/research engines and verification modules |
| `tools/` | formatter, linter, docs, CI, LSP, DAP, editor integrations |
| `docs/` | language spec, bytecode format, architecture, bootstrap, tutorials |
| `tests/` | verification, conformance, benchmark, and ecosystem smoke suites |

## Quickstart

```bash
make build          # build stage0 seed/machine/JIT
make demo           # compile + run examples/hello.tech
make test           # deterministic bootstrap selfcheck
make test-all       # original full evolution battery
make native         # compile bench_int.tech to native x86-64 and run it
make kernel-test    # boot the modular TECH OS kernel on the model
```

The new `tech` convenience command mirrors the planned ecosystem CLI:

```bash
./tech build
./tech run examples/hello.tech
./tech test
./tech fmt
./tech lint
./tech doc
./tech ci
./tech install
```

Direct low-level driver usage remains available:

```bash
./techc compile examples/hello.tech -o build/hello.tbc
./techc run build/hello.tbc
./techc native examples/bench_int.tech -o build/bench_int.techbin
./techc runbin build/bench_int.techbin
./techc cross examples/bench_int.tech --arch 2 -o build/aarch64.techbin
./techc package examples/hello.tech -o build/hello.bin
./techc nl tests/nl_program.txt --run
./techc link tests/link_demo/main.tech build/linked.tech
./techc selfcheck
```

## Validation targets

Original verification remains:

```bash
make test
make test-all
make test-cross
make test-jit-builtin
make test-regalloc
make test-tier
make test-unvm
```

The ecosystem expansion added these targets:

```bash
make test-spec                 # SPEC.md and PEG grammar are present
make test-conformance          # TECH 1.0 starter conformance suite
make test-syscall              # syscall facade + runtime smoke
make test-runtime              # pure runtime landing zone
make test-pure                 # tracks C-elimination blockers
make test-bootstrap-pure       # current fixed point plus pure migration gate
make test-jit-pure             # pure JIT coordinator + emitters
make test-cross-pure           # architecture emitter paths
make test-jit-builtin-pure     # pure builtin-call landing zone
make test-simd-pure            # SIMD path tracked against existing suites
make test-tools-pure           # ecosystem TECH tools compile
make test-ecosystem            # combined expansion smoke test
```

## Language and specification

The normative language specification is now `docs/SPEC.md` with a PEG grammar in
`docs/grammar.peg`.

TECH 1.0 covers the implemented S1 core plus the D2/S1-S5 and UNVM extensions
that the repository already exercises: declarations, typed buffers, functions,
`FLOW`, `WHILE`, `IF/ELSE`, `MATCH`, `PARALLEL FLOW`, `ASYNC`/`AWAIT`, `YIELD`,
`META`, units, filesystem/network/runtime builtins, and bytecode metadata.

Legacy details and verified implementation notes remain in `docs/LANGUAGE.md`.
Bytecode format details remain in `docs/FORMATS.md`.

## Standard library

The standard library is pure `.tech` source. Existing modules include math,
signal processing, matrices, compression, filesystem, patterns, PGO, scheduler,
mempool, GPU, NUMA, distributed coordination, and NL dictionaries.

The expansion added these module landing zones:

- `stdlib/syscall.tech` — raw syscall facade and constants
- `stdlib/platform*.tech` — Linux/macOS/Windows abstraction shims
- `stdlib/string.tech` — string and byte-buffer helpers
- `stdlib/json.tech` — JSON-lite parser/serializer primitives
- `stdlib/http.tech` — HTTP request/response helpers
- `stdlib/crypto.tech` — integrity and crypto facade seeds
- `stdlib/time.tech` — time facade
- `stdlib/collections.tech` — stack/queue/map helper seeds
- `stdlib/random.tech` — deterministic RNG helpers
- `stdlib/log.tech` — structured logging facade
- `stdlib/test.tech` — small assertion/test framework
- `stdlib/regex.tech` — regex-lite matching helpers
- `stdlib/encoding.tech` — hex/URL/base encoding seeds
- `stdlib/archive.tech` — TECHPKG/archive helper seeds
- `stdlib/ffi.tech` — C/Python/Rust ABI bridge facade

See `docs/STDLIB.md` for the detailed reference.

## Ecosystem roadmap now represented in-tree

| phase | in-tree artifacts |
|---|---|
| E1 stable spec | `docs/SPEC.md`, `docs/grammar.peg`, `tests/conformance/` |
| E2 build system | `tech.toml`, `bootstrap/stage1/build.tech`, `./tech build` |
| E3 package manager | `bootstrap/stage1/install.tech`, `./tech install` |
| E4 registry | `bootstrap/stage1/registry.tech` |
| E5 stdlib expansion | new `stdlib/*.tech` modules listed above |
| E6 documentation | `tools/doc.tech`, tutorials, cookbook, migration guide |
| E7 IDE/editor support | `tools/lsp.tech`, VS Code, Vim, Emacs, Tree-sitter skeletons |
| E8 debugger | `bootstrap/stage1/debugger.tech`, `tools/dap.tech` |
| E9 formatter/linter | `tools/fmt.tech`, `tools/lint.tech`, `tech.fmt.toml` |
| E10 FFI | `stdlib/ffi.tech`, spec syntax placeholder |
| E11 CI/CD | `tools/ci.tech`, `tech.toml [ci]` |
| E12 cross-platform | `stdlib/platform*.tech`, target entries in `tech.toml` |

## Self-hosting invariant

The compiler compiles itself to a fixed point:

```text
stage0 C seed -> s1 -> s2 -> s3
sha256(s1) == sha256(s2) == sha256(s3)
```

`./techc selfcheck` verifies:

1. `s1 == s2 == s3` byte-identical deterministic self-compilation;
2. the TECH compiler reproduces the C seed output for the bootstrap tests;
3. the TECH VM runs compiled test programs with expected output.

The pure-runtime goal is to move the cold-start boundary from C binaries to a
verified `.tbc`/TECHPKG golden seed. That work is tracked in
`docs/PURITY_STATUS.md` and `docs/BOOTSTRAP_EVOLUTION.md`.

## Documentation index

- `docs/SPEC.md` — TECH 1.0 normative specification
- `docs/grammar.peg` — grammar seed for formatter, linter, LSP, Tree-sitter
- `docs/LANGUAGE.md` — implementation semantics and legacy language notes
- `docs/FORMATS.md` — `.tbc`, `.techbin`, and metadata formats
- `docs/STDLIB.md` — standard library reference
- `docs/PIPELINE.md` — compiler/evolution pipeline
- `docs/BOOTSTRAP_EVOLUTION.md` — bootstrap status and C-elimination analysis
- `docs/PURITY_STATUS.md` — current blockers to removing stage0 C
- `docs/architecture.md` — high-level architecture guide
- `docs/tutorials/` — tutorial starts
- `docs/cookbook/` — common recipes
- `docs/MIGRATION.md` — release migration notes

## Notes for contributors

- Keep new runtime/tooling code in `.tech` unless it is explicitly stage0
  quarantine code.
- Add or update conformance tests whenever syntax or semantics change.
- Keep `docs/SPEC.md`, `docs/grammar.peg`, formatter/linter/LSP behavior, and
  compiler behavior aligned.
- Never claim the stage0 C layer has been deleted until `test-bootstrap-pure`
  proves the pure golden-seed chain without C execution.
