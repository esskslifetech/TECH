# Bootstrap Evolution (Plan Phase C) — Status and Gap Analysis

Authoritative record of the Phase C execution against the plan's four
stages. Verified with `make test-bootstrap`.

## C1 — TECH-native bootstrapper

**The bootstrapper exists and is `bootstrap/stage1/vm.tech`.** The plan's
C1.1 ("self-contained `.tbc` interpreter written in .tech implementing the
full ISA + builtins") is precisely what the repo's `.tech` VM already is.
Deliverables completed in this phase:

| Step | Status | Evidence |
|------|--------|----------|
| C1.1 interpreter in .tech | DONE (pre-existing `vm.tech`) | runs every compiled program |
| C1.3 determinism vs `vm.c` | DONE, automated | `make test-bootstrap` runs the corpus through both machines and `cmp`s the outputs: **byte-identical** |
| C1.2 JIT the bootstrapper | **BLOCKED — documented gap** | below |
| C1.4 retire vm.c | Blocked by C1.2 | vm.c remains the machine ("CPU") |

### C1.2 gap matrix (measured, not estimated)

`./techc native bootstrap/stage1/vm.tech` fails immediately:

```
techbin: builtin 28 unsupported at instr 1
```

The JIT (`jit.c`, all three arch backends) emits no builtins at all —
builtin 28 is `arg`. The bootstrapper needs (minimally): `arg` (28),
`load` (22), buffer ops (3/4), `slice` (29), `strbuf` (27), `mkstr` (30),
plus the full ALU/control ISA (supported). To self-JIT, `jit.c` must grow
a builtin runtime (the same syscall/host shims vm.c already has). That is
an explicit, bounded work item: extend jit.c's builtin table; no language
changes are needed. Until then, `techc native` fully supports **pure
computation** (verified: `examples/bench_int.tech` → x86-64, AArch64,
RISC-V; `make test-cross`).

## C2 — compiler seed elimination

| Step | Status |
|------|--------|
| C2.1 golden bytecode snapshot | DONE: `build/golden/s1.tbc` + `s1.sha256` (from `make test-bootstrap`) |
| C2.2 bootstrapper interprets golden `.tbc` | DONE: `s2/s3` are produced by `vm.tech` interpreting `s1`/`s2` on the C machine (`./techc selfcheck`) |
| C2.3 self-fixed-point | DONE: s1 == s2 == s3 byte-identical, enforced by selfcheck |
| C2.4 archive the C seed | DOCUMENTED: `compiler.c`/`vm.c` are only needed to cold-start a machine; the language toolchain is 100% .tech above them. They are the "CPU", not the toolchain |

## C3 — direct-to-binary compiler

DONE as the **TECHPKG self-contained executable**: `./techc package`:

```
[ C machine (runtime, statically linked into the file as bytes) ]
[ embedded .tbc (code + constants + symbols + patterns + metadata) ]
[ u64 tbc_len ][ "TECHPKG\0" ]
```

`vm.c` recognizes the trailer and executes the embedded `.tbc` with no
external files — the plan's "single statically-linked binary; binary
contains code section, data section, .tbc metadata, and the TECH runtime
(inlined)". Verified: `./build/hello.bin` runs standalone. A raw
AST→machine-code emitter (no .tbc inside) remains future work; the JIT
already proves the codegen, the container is what is new here.

## C4 — TECH linker

DONE at two levels:

- `mcp/link.tech` — the plan's `stdlib/linker.tech` role: resolves the
  `IMPORT` dependency graph recursively, dedupes, detects cycles, and
  emits one statically-linked `.tech` with no external references
  (`./techc link`; tests: `make test-link`).
- The TECHPKG trailer above resolves the *binary* level: the packaged
  executable has no runtime dependencies beyond libc/host syscalls.


## 2026 Pure TECH expansion update

The ecosystem expansion added concrete pure-replacement landing zones without
misrepresenting the current bootstrap state:

| replacement target | new TECH artifact | current verification |
|---|---|---|
| `vm.c` | `bootstrap/stage1/runtime.tech` + `stdlib/syscall.tech` | `make test-runtime`, `make test-pure` |
| `jit.c` | `bootstrap/stage1/jit.tech`, `emit_x86.tech`, `emit_aarch64.tech`, `emit_riscv.tech` | `make test-jit-pure`, `make test-cross-pure` |
| `compiler.c` | golden `.tbc` fixed-point path | `./techc selfcheck`, `make test-bootstrap-pure` |

The C files remain present because this workspace still requires the stage0
machine to execute the compiler. Deletion is blocked until the compiler can
lower the `SYSCALL` primitive to native instructions and the runtime fixed point
`rt1 == rt2 == rt3` is proven without C execution. The status is summarized in
`docs/PURITY_STATUS.md`.
