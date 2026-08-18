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
  -> jit.c (the machine's x86-64 backend, Phase A4)
  -> .techbin   (TECHBIN container, arch 1 = x86-64)
  -> native code executed directly (mmap + exec)
```

`techc native <file.tech> -o out.techbin` compiles through the .tech
compiler then JITs the integer core to x86-64; `techc runbin` runs it.
Measured: ~11× faster than the C interpreter, 1500×+ faster than the
.tech VM (see docs/PERFORMANCE.md). User function calls (recursion,
locals, nested) are native too.

## New phases (this build)

* **D1 — floats in the native JIT**: SSE2 arithmetic, sqrt, comparisons,
  int↔float conversion, float globals + output. `fbench` (3M float ops):
  63 ms native vs 543 ms C machine, byte-identical.
* **D2 — `PARALLEL FLOW` + `MATCH`**: new syntax, both verified.
* **D3 — nested call-result typing**: `mkstr(strbuf(x))[i]` works.
* **S3 — deterministic scheduler** (`stdlib/scheduler.tech`): EDF meets
  every deadline, FIFO misses.
* **N1 — networking**: `net_connect/net_send/net_recv/net_close` host
  builtins; a .tech HTTP client fetched `200 OK` from a live server.

## Domain libraries (C2/C4)

```
stdlib/finance.tech   fixed-point cents + hash-chained append-only ledger
stdlib/grid.tech      2D grid, toroidal neighbors, heat-equation solver
```

Used via `IMPORT` (Phase E). Verified in `examples/domain_demo.tech`:
heat energy conserved to the exact total, ledger tamper detected.
