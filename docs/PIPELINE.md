# The Toolchain

Everything is `.tech`: `compiler.tech` is the compiler, `vm.tech` is the
VM, and the only non-.tech component is the C machine (`stage0/vm.c`) that
interprets `.tbc`.

## Compiling

```
TECH source (.tech)
  -> compiler.tech (the compiler, written in TECH, run on the C machine)
  -> .tbc   (TECH bytecode)
```

The compiler is a single-pass recursive-descent compiler over the S1
core: it lexes (5 keywords, operators, literals, `$`-metavariables,
`@`-directives), parses expressions with three precedence levels, parses
types (`int<N>`, `float<N>`, `bool`, `str<enc>`, `buf<N[,T]>`, `set<T>`,
`ref<T>`, `null`), builds a statement tree, and emits variable-length
bytecode with label fixups, a constant pool, a symbol table, and a
function table. It is itself compiled by the C seed (`stage0/compiler.c`)
or by itself (`s2`).

## Running

```
.tbc
  -> vm.tech (the VM, written in TECH, run on the C machine)
  -> output
```

`vm.tech` loads the `.tbc` container (header, constants, symbols,
functions, code), sets up slots and defaults from the symbol table, and
executes the stack machine: frames for user calls, counted loops,
branches, and the builtin library (set/buf/field ops, math, save/load,
strbuf, fnv1a, f64bits, arg, slice, mkstr). Host services (file I/O,
hashing, string creation) are forwarded to the C machine so semantics are
identical everywhere.

## The machine

`bootstrap/stage0/vm.c` is a standalone C interpreter for `.tbc` — the
"CPU". It implements the full bytecode ISA and the builtin library.
Programs, the compiler, and the VM all run on it; only this file is not
written in `.tech`.

## Bytecode and binary formats

`docs/FORMATS.md` describes the `.tbc` container (16-byte header +
meta/consts/syms/code/patterns/funcs sections), the 52-instruction ISA
plus documented extensions, and the variable-length encoding.

## Native execution (Phase A4)

```
.tbc
  -> jit.c (the machine's native backend, Phase A4)
  -> .techbin   (TECHBIN container, arch 1 = x86-64, 2 = AArch64, 3 = RISC-V)
  -> native code executed directly (mmap + exec)
```

`techc native <file.tech> -o out.techbin` compiles through the .tech
compiler then JITs the integer core to x86-64; `techc runbin` runs it.
`techc cross <file.tech> --arch 2|3` emits AArch64 / RISC-V blobs (all
three share one instruction stream + type stack and produce identical
`OUT` streams — `make test-cross`). The JIT compiles **pure computation
with zero builtins**; any builtin call makes the blob bail to the
interpreter with `builtin N unsupported` (the measured gap on the
C-elimination path — see docs/BOOTSTRAP_EVOLUTION.md).

## Implemented phases

* **D1 — floats in the native JIT**: SSE2 arithmetic, sqrt, comparisons,
  int↔float conversion, float globals + output (`examples/fbench.tech`).
* **D2 — `PARALLEL FLOW` + `MATCH`**: new syntax, both verified.
* **D3 — nested call-result typing**: `mkstr(strbuf(x))[i]` works.
* **N1 — networking**: `net_connect/net_send/net_recv/net_close` host
  builtins; the distributed suite (`make test-dist`) runs two real TCP
  nodes against them.
* **S — super computation** (`stdlib/`): deterministic static work
  partitioning (`scheduler.tech`, THREAD fan-out with race-free ownership),
  memory pools/alignment (`mempool.tech`), device-model GPU
  (`gpu.tech`), NUMA-tagged addressing (`numa.tech`), distributed
  coordination (`distributed.tech`). Kernel process scheduling (RR and
  EDF) lives in `kernel/core.tech`.
* **Journaling filesystem** (`stdlib/fs.tech`, restored after upstream
  removal): WAL with commit/rollback/redo — `make test-fs`.

(Upstream once shipped `stdlib/finance.tech`, `stdlib/grid.tech`,
`stdlib/async.tech` and `examples/domain_demo.tech`; they were deleted in
the "research features removed" commit and are not part of the current
tree — the stdlib file list in README.md is authoritative.)

## The evolution pipeline (on top of the core)

```
.tech source
  -> Pass 2  mcp/pass2_patterns.tech    pattern-recognition annotation
  -> Pass 3  mcp/pass3_optimize.tech    constant folding + propagation
  -> (advise) mcp/pgo_advise.tech       .tpgo profiles -> hot/warm/cold
  -> compiler.tech                      unchanged single-pass core
  -> .tbc
  -> (optional) techc link              multi-level IMPORT flattening
  -> (optional) techc package           TECHPKG standalone native binary
```

* **NL frontend**: `.txt` (TECH-Speak) -- `nlp/nl_parse.tech` -->
  `.tech` -- the same core pipeline. `techc nl file.txt --run`.
* **Comment-to-code**: `nlp/comment_expand.tech` expands action comments
  (`# add 5 to acc`) into statements, leaves prose alone.
* **Kernel**: `kernel/kernel_main.tech` compiles like any program
  (`make kernel`) and boots under the model (`make kernel-test`);
  `make qemu` targets the multiboot stub on QEMU hosts.

Full per-item detail: `docs/EVOLUTION.md`. The semantic rules these
passes obey (void builtins, `/` float, FLOW ranges, slots, IMPORT,
trampolines) are the "Verified implementation semantics" section of
`docs/LANGUAGE.md`.


## Ecosystem command pipeline

The planned high-level `tech` CLI now has an in-tree wrapper and TECH command
cores:

```text
./tech build      -> bootstrap/stage1/build.tech
./tech install    -> bootstrap/stage1/install.tech
./tech fmt        -> tools/fmt.tech
./tech lint       -> tools/lint.tech
./tech doc        -> tools/doc.tech
./tech ci         -> tools/ci.tech
LSP/DAP services  -> tools/lsp.tech / tools/dap.tech
Registry service  -> bootstrap/stage1/registry.tech
Debugger core     -> bootstrap/stage1/debugger.tech
```

`make test-tools-pure` compiles these TECH cores. `make test-ecosystem` combines
the command-core check with the TECH 1.0 spec/conformance, runtime, and JIT
landing-zone checks.

## Pure runtime/JIT pipeline

The target pipeline for removing the stage0 C layer is now represented by:

```text
stdlib/syscall.tech             raw OS boundary facade
bootstrap/stage1/runtime.tech   bytecode executor/runtime in TECH
bootstrap/stage1/jit.tech       JIT coordinator in TECH
bootstrap/stage1/emit_*.tech    architecture-specific machine-code emitters
```

Current tests validate presence and compilability; full parity gates remain:
`test-runtime` must become VM-output parity across the corpus, `test-pure` must
prove `rt1 == rt2 == rt3`, and `test-bootstrap-pure` must prove the compiler
fixed point from a pure golden seed.
