# TECH Language Specification 1.0

Status: normative source of truth for TECH 1.0.

TECH 1.0 is the stabilized union of the implemented S1 core, D2 typed data,
S1-S5 runtime features, and the UNVM extensions already represented in this
repository. Future versions must update this file, `docs/grammar.peg`, and the
conformance suite in the same change.

## 1. Lexical structure

* Source files are UTF-8 text.
* `#` starts a line comment that runs to end of line.
* Identifiers match `[A-Za-z_][A-Za-z0-9_]*` and are case-sensitive.
* Integer literals are decimal unless a future profile explicitly marks another
  radix. Floating literals use decimal point notation.
* String literals use double quotes and produce `str<utf8>` values; `strbuf`
  converts a string to a mutable byte buffer.

## 2. Types

* `int<8|16|32|64|128|256>`: signed integer words with two's-complement
  arithmetic at the storage width.
* `float<32|64|128>`: IEEE-style floating values where implemented by the
  active profile.
* `buf<>` and `buf<N, T>`: growable and fixed-capacity buffers.
* `str<ascii|utf8>`: immutable string values.
* `data<field:type, ...>`: explicitly declared product data.
* `unit<M,L,T>`: dimensional metadata checked at compile time.
* `ref<T>` and `null`: optional references used by runtime, platform, and FFI
  layers.

## 3. Declarations and assignment

`DECL name : type = expr` introduces a typed binding. Reassignment uses
`name = expr`. Compound arithmetic assignment is equivalent to an evaluated
binary expression followed by assignment.

## 4. Control flow

* `IF cond { ... } ELSE { ... }` selects blocks.
* `WHILE cond { ... }` repeats while true.
* `FLOW i IN a..b { ... }` is canonical counted iteration.
* `MATCH value { ... }` is structural selection where supported by the active
  profile.
* `PARALLEL FLOW` preserves deterministic output ordering unless explicitly
  marked otherwise.

## 5. Functions and modules

Functions use `FUNC name(arg : type, ...) : return_type { ... }`. Omitted return
means no return value. `RETURN expr` exits a function. `IMPORT` resolves source
units through the build/linker graph.

## 6. Expressions and builtins

Expressions include arithmetic, comparisons, boolean operators, calls, buffer
indexing, and typed literals. TECH 1.0 builtins include `len`, `strbuf`,
`mkstr`, `save`, `load`, `slice`, `arg`, `sys_ms`, `sys_rand`, `fnv1a`, buffer
load/store semantics, and the filesystem/network builtins documented in
`docs/STDLIB.md`.

## 7. Output and I/O

`YIELD expr` appends a deterministic line to the program OUT stream. Host I/O is
exposed only through standard library layers; the pure runtime lowers those
calls to the syscall layer.

## 8. Concurrency

`THREAD`, `ASYNC FUNC`, and `AWAIT` are deterministic at the language boundary.
Schedulers may use OS threads internally but must preserve specified OUT order
and memory synchronization guarantees.

## 9. META directives

`META @name(args...)` attaches compile-time metadata. TECH 1.0 standardizes:
`@spec_version(1,0)`, `@platform(...)`, `@arch(...)`, `@debug(true|false)`,
`@deprecated(since, removal)`, `@packed`, `@align(N)`, and optimization hints
such as `@elim`.

## 10. Raw syscall primitive

The only sanctioned impurity for the fully-pure runtime profile is:

```tech
SYSCALL <number>(arg1, arg2, ...) -> result
```

Until native lowering is complete, `stdlib/syscall.tech` provides named wrappers
with deterministic fallback behavior so the rest of the ecosystem can be built
and tested on the existing machine.

## 11. FFI

`EXTERN C`, `EXTERN PYTHON`, and Rust-through-C declarations are specified as an
extension profile. Calls are mediated by `stdlib/ffi.tech`; no package may hide
transitive C dependencies and still claim pure TECH status.

## 12. Packaging and build metadata

Every `.tbc` produced by a TECH 1.0 compiler must record
`META @spec_version(1, 0)`. Projects use `tech.toml`; reproducible builds compare
SHA-256 output across repeated builds.

## 13. Deprecation policy

A deprecated feature warns for one major version and becomes a compile error at
its declared removal version.
