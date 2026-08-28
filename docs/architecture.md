# TECH Architecture Guide

TECH is organized into four layers:

1. **Language and compiler**: `bootstrap/stage1/compiler.tech` parses `.tech`
   and emits `.tbc`.
2. **Runtime**: `bootstrap/stage1/runtime.tech` is the pure replacement target
   for the C machine.
3. **Native code**: `bootstrap/stage1/jit.tech` and `emit_*.tech` emit machine
   code from bytecode/register IR.
4. **Ecosystem**: build, package, registry, docs, IDE, debugger, formatter,
   linter, and CI tools are ordinary TECH programs.

Bootstrap invariant: every generation must be byte-identical after the fixed
point. Ecosystem commands must be implemented in TECH and packaged as TECHPKG
binaries once the pure runtime is capable of direct OS communication.
