# Pure TECH Transition Status

This repository now contains TECH-native landing zones for the pure runtime,
pure JIT, platform syscalls, and ecosystem commands. The existing C seed files
remain quarantined in `bootstrap/stage0/` because they are still required to run
the current compiler in this workspace.

## Implemented by this expansion

* `stdlib/syscall.tech` and `stdlib/platform.tech` define the OS abstraction.
* `bootstrap/stage1/runtime.tech` mirrors the VM boundary in TECH.
* `bootstrap/stage1/jit.tech` plus architecture emitters define pure codegen.
* Build, install, registry, debugger, formatter, linter, LSP, DAP, and CI entry
  points now exist as TECH source files.
* `docs/SPEC.md` and `docs/grammar.peg` establish TECH 1.0.
* `tests/conformance/` provides executable starter clauses.

## Remaining hard blockers before deleting C

1. Lower `SYSCALL` to native instructions in the compiler.
2. Replace `bootstrap/stage0/vm.c` with a self-hosting `runtime.tech` binary.
3. Port the complete `jit.c` native backend behavior to TECH emitters.
4. Prove fixed points: `rt1 == rt2 == rt3` and `s1.tbc == s2.tbc == s3.tbc`
   using only TECH artifacts.

The Makefile targets named `test-*-pure` validate scaffold presence today and
are intentionally strict about reporting these blockers instead of pretending
that C has already been removed.
