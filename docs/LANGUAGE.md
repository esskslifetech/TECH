# TECH Language Notes

> Normative spec update: `docs/SPEC.md` is now the TECH 1.0 source of truth,
> and `docs/grammar.peg` is the machine-readable grammar seed used by the
> formatter, linter, LSP, and Tree-sitter work. This file remains as the
> implementation-semantics and historical language notes document.

The whole language is built from **5 statement types** plus assignments
inside blocks. Everything else is structure or expression.

## Statements

```
DECL  <name> : <type> = <expression>     declare a value
FLOW  [name] ...[ranges] { block }       expand a computation over ranges
FILTER ...[-1..2, -1..2] { block }       nested stencil window (a FLOW form)
BIND  <source> => <target>               alias / reference
YIELD <expression>                       output a value
META  @directive(args)                   compiler directive
<lvalue> <op>= <expression>              assignment (in blocks and top level)
```

`FLOW` without `...` is a plain block. `FILTER` is `FLOW` marked as a
nested stencil window (used by convolution detection).

## Types

```
int<8|16|32|64|128|256>   float<32|64|128>   bool
str<utf8|utf16|ascii>     buf<bytes>         buf<bytes, elem-type>
data<name:type, ...>      set<T>             ref<T>     fn<...>     null
unit<M, L, T>             (compile-time dimensional analysis; M = mass,
                           L = length, T = time exponents — see below)
```

* `buf<N, float<64>>` — a byte buffer with a typed element (extension;
  the plan's `buf<bytes>` remains raw-byte access).
* `data<...>` — inline structured data; fields may be scalars, buffers,
  sets, or nested data.
* All types are fully specified at declaration. No inference.

## Operators

```
ARITH   + - * / % ** ////          (//// = integer floor division)
BIT     & | ^ ~ << >> >>>          (>>> logical, >> arithmetic)
LOGIC   && || ! ->                 (-> implication)
COMP    == != < > <= >=
STRUCT  . :: @ $                   (@ meta tag, $ metavariable)
PIPE    |>  =>                     (expr |> f  ==  f(expr))
RANGE   .. ...                     (... = expand)
```

## The EXPAND operator

```
FLOW iterate ...[0..1000000] {
    out[$i] = $i * 2 + 1
}
```

`...` means "expand semantically across the full range". Ranges are
**half-open** (`a..b` = `[a, b)`) — this matches the plan's own arithmetic
(0..1000000 → 1,000,000 iterations; 2..100 → 98). Loop metavariables are
positional: `$i, $j, $k, ...` (outer→inner), and `$fi, $fj, ...` inside
`FILTER` windows.

The compiler does **not** unroll: it builds a symbolic loop node and counts
iterations arithmetically. The matmul pattern (`C[$i*N+$j] += A[$i*N+$k] *
B[$k*N+$j]`, 3 equal dims) is recognized and emitted as a single
`CALL_PATTERN` instruction with a pattern-table entry (semantic ops
`5·N³`); the VMs execute it natively. Everything else is emitted as
nested runtime counted loops (`LOOPINIT`/`ILOAD`/`LOOP`, one label per
dimension) — multi-dimension FLOW loops work correctly.

## Units (compile-time dimensional analysis)

`unit<M, L, T>` declares a quantity with mass/length/time exponents
(e.g. `unit<1,1,-2>` = kg·m·s⁻² = force). The compiler checks every
assignment and declaration: multiplication/division add/subtract
exponents, addition requires matching units, plain numbers are
dimensionless. A mismatch is a compile error (the compiler writes no
output). Verified: `F = m * a` compiles, `mass = length` is rejected.

```tech
DECL F : unit<1, 1, -2> = m * a     # kg·m/s²  (valid)
DECL bad : unit<1, 0, 0> = d        # mass = length  (compile error)
```

## D2: PARALLEL FLOW and MATCH

```
PARALLEL FLOW ...[ranges] { block }     parallel semantics == sequential
                                        (identical output by construction)
MATCH <expr> {
    CASE <lit> { ... }                  dispatch on a literal value
    CASE <lit> { ... }
    ELSE { ... }
}
```

`MATCH` is desugared at compile time into `IF/ELSE IF` chains (one
CASE per line, braces on their own lines in the v1 form). `PARALLEL
FLOW` compiles exactly like `FLOW` — parallel execution must produce
byte-identical output, so the sequential form is the reference.

## D2: MACRO and ASYNC

```
MACRO NAME = body                      object-like macro (single line)
MACRO NAME(p1, p2) = body              function-like macro (single line)

ASYNC FUNC task(state : int<64>) : int<64> { ... }
AWAIT <expr>                           suspend one step; return next state
```

- Macros are expanded textually in a single pass before lexing.
  Arguments substitute as raw text; nested expansion is NOT performed
  (v1); expansion is skipped inside `"..."` strings and after `#`.
- `call_fn(id, x)` (builtin 41) invokes user function #id at runtime —
  the primitive used by the ASYNC scheduler to dispatch task steps.
- `ASYNC FUNC` marks a coroutine as a step function: each call runs one
  step; `AWAIT expr` sets the reserved flag `__coro_susp = 1` and
  returns `expr`; `RETURN v` completes the task. Locals are not
  preserved across steps in v1 — carry state in parameters.
- Cooperative schedulers are built directly on `call_fn(fn_id("name"), arg)`
  trampolines — see `kernel/core.tech`, whose process driver runs rounds of
  tasks through exactly this mechanism.
  (The former `stdlib/async.tech` helper was removed upstream; the
  language-level `ASYNC`/`AWAIT` markers above remain in the compiler, and
  the NL frontend generates the same shape.)

## META directives

```
META @optimize(pattern:matmul)          hint which pattern to look for
META @optimize(pattern:convolution, kernel:gaussian_5x5)
META @elim(safe | strict | none)        dead-code elimination mode
META @known(pattern:fibonacci)
```

`@elim(safe)` is semantics-preserving. `@elim(strict)` additionally drops
unused stores and pure calls. `@elim(none)` disables elimination.

Evolution-phase directives (tooling-level: consumed by the passes in
`mcp/`, the schedulers, and the kernel manifest — the core compiler treats
unknown directives inertly, so modules carrying them still compile and run
identically):

```
META @optimize(pattern:<name>)          inserted automatically by mcp/pass2_patterns.tech
META @register_pattern(name:...)        declare a pattern in stdlib/patterns.tech format
META @parallel_threshold(64)            min elements before THREAD fan-out pays off
                                        (stdlib/scheduler.tech: sched_choose)
META @target(gpu)                       mark a kernel body for the device-model GPU
                                        (stdlib/gpu.tech launch path)
META @module(name:X, provides:..., requires:...)
META @load(after:mod)                   kernel module identity/dependencies +
                                        load ordering (kernel/manifest.tech)
```

## Example

```tech
DECL N : int<32> = 10000
DECL mat_a : data<rows:int<32>, cols:int<32>, data:buf<800000000, float<64>>> = null

META @optimize(pattern:matmul)

FLOW multiply ...[0..N, 0..N, 0..N] {
    mat_c.data[$i * N + $j] += mat_a.data[$i * N + $k] * mat_b.data[$k * N + $j]
}

YIELD mat_c
```

## Language extensions over the architecture plan

Documented deviations/additions (the plan left these corners open):

| Item | Decision |
|------|----------|
| Expand range semantics | `a..b` is half-open `[a, b)` (matches the plan's math) |
| Typed buffers | `buf<N, T>` with element stride; `buf<N>` is raw bytes |
| Comments | `#` line, `/* ... */` block |
| Boolean literals | `true` / `false` |
| Compound assignment | `+= -= *= /= %= &= |= ^= <<= >>=` |
| Bare `@directive` | allowed without the `META` keyword |
| `BIND` | functional: both names share one storage address |
| `FILTER` | functional: compiled as a ranged FLOW (stencil window) |
| `YIELD` | multiple yields execute in order; program halts after the last |

## Builtins (math & I/O extensions)

Beyond the core set, the machine provides float math builtins
`sqrt`, `pow`, `cos`, `sin`, `exp`, `log` (natural), bit reinterpretation
`f64bits` (pure bit-cast both directions), byte-buffer `strbuf`/`slice`/`len`,
`sha256`, `sys_ms`, `sys_rand`, sockets `net_connect/net_send/net_recv/net_close`,
dynamic dispatch `call_fn(id, x)` and `data_new`. `exp`/`log` were added with
the A1/A2 ML library (boundary: user functions start at call id 44).

## S1: THREAD and atomics

```
THREAD <count> { ... }            run the block in <count> parallel threads
thread_id()                       current thread id (0..count-1, else 0)
atomic_add(addr, delta) -> old    addr += delta atomically; returns old
atomic_cas(addr, exp, new) -> old compare-and-swap; returns old
fence()                           memory ordering barrier (void)
lock(addr) / unlock(addr)         spinlock keyed by a global slot (void)
```

- Each thread starts with an empty operand stack; **globals are shared**;
  DECLs inside a THREAD body become per-thread frame locals (the body is a
  new scope, exactly like a function body). Nested THREAD is rejected.
- The C machine (`vm.c`) executes bodies on real pthreads; the `.tech` VM
  (`vm.tech`) executes them serially. Both merge per-thread OUT streams in
  thread-id order and share the same atomics semantics, so a race-free
  program prints byte-identical output on both — the parallel implementation
  must equal the sequential one.
- Bytecode: `ATOMIC_ADD`(61) `ATOMIC_CAS`(62) `FENCE`(63) `LOCK`(64)
  `UNLOCK`(65) `THREAD`(66) `THREAD_END`(67) `THREAD_ID`(68).
- Native backends (jit.c, arch 1-3) reject these opcodes with a clear error
  and fall back to the interpreter.

## S4: journaling filesystem (stdlib/fs.tech)

A crash-consistent filesystem written entirely in .tech, stored as a
word-addressed byte image (`save`/`load`):

```
fs_init(path) / fs_mount(path) / fs_unmount()
fs_create(name, data)   fs_write(name, data)   fs_read(name, out)
fs_rename(old, new)     fs_delete(name)        fs_exists(name)
fs_stat(name)           fs_count()             fs_list(out)
fs_create_upto / fs_write_upto(name, data, stage)   # crash injection
```

- **Write-ahead journaling**: every mutation is (1) appended to the
  journal (uncommitted), (2) committed, (3) check-pointed (applied +
  entry cleared). Recovery on `fs_mount` scans the journal: committed
  entries are re-applied (redo), uncommitted entries are discarded
  (rollback) — a file is never torn.
- Multi-step operations order their journal entries so every committed
  prefix is a consistent state (e.g. delete clears the directory entry
  before freeing the block; write applies the data block before the
  inode size).
- v1 scope (documented): one 64-byte data block per file; write = two
  atomic journal ops (data, then size); 16 directory entries / 15
  inodes; journal resets after each checkpoint (no wrap needed).
- `fs_write_upto(name, data, 1|2)` simulates a power failure after the
  journal append (rollback) or after the commit (redo) — verified in
  `examples/fs_test.tech`.

## S2: raw I/O (mmap / ioport / DMA / interrupts)

Machine builtins (44-52) exposing a small, deterministic hardware model:

```
mmap(path, mode) -> slot        memory-map a file (0 read, 1 write, 2 rw;
                                missing files map to empty in write modes)
mmap_buf(slot) -> buf<>         the mapped buffer (byte-addressable)
msync(slot) -> 0/-1             flush the buffer back to its file
dma_transfer(src, dst, n) -> n  bulk byte copy between mapped slots
ioport_read(port) -> val        I/O port read
ioport_write(port, val) -> 0    I/O port write
interrupt_register(irq, name)   register a handler function BY NAME (->1/0)
interrupt_raise(irq) -> result  invoke the handler synchronously, return it
fn_id(name) -> id               runtime id of a function by name (-1 if none)
```

- **Port map**: `0 STATUS` (bit0 dma busy, bit1 dma done; read clears done),
  `4 CMD` (0x01 start DMA, 0x02 raise IRQ 7), `8 DMA_SRC slot`,
  `12 DMA_DST slot`, `16 DMA_LEN bytes`, `20 DMA_ERR`.
- Interrupt handlers are user functions `fn(irq) : int<64>`; `interrupt_raise`
  calls them synchronously (the handler's `RET` leaves its result on the
  operand stack, so it becomes the builtin's return value). `fn_id`/register
  by name use the function names recorded in the `.tbc` function table.
- The `.tech` VM mirrors the C machine's semantics serially; all results are
  byte-identical (verified in `examples/io_test.tech`).
- v1 limits: 16 mapped slots; the DMA engine is synchronous (busy is always 0
  after CMD returns); interrupts are software-raised (no async delivery).

## S5: TECH OS — peek/poke/port ops and the bare-metal kernel

```
peek(addr) -> val       8-byte load from an absolute address
poke(addr, val)         8-byte store to an absolute address
port_in(port) -> byte   x86 port read (inb)
port_out(port, byte)    x86 port write (outb)
```

- On the **interpreters** (C machine + .tech VM) these hit a fake 64 KiB
  RAM array and a 256-byte fake port array — deterministic and safe. The
  kernel's drivers (`kernel/driver_vga.tech`, `driver_uart.tech`, …) run
  against exactly this model under `make kernel-test`.
- The **JIT (arch 1)** emits real `mov [addr],rax` / `mov rax,[addr]` and
  `in al,dx` / `out dx,al` — this is how a TECH OS kernel talks to VGA
  (0xB8000) and the COM1 UART (0x3F8) on bare metal.
- **TECH OS kernel** (`kernel/`): the modular kernel (12 .tech modules —
  config, mm, core scheduler, syscall table, drivers, audit, manifest,
  shell) boots on the machine model via `make kernel-test`, printing
  `KERNEL BOOT: OK` over the UART/VGA model, with sha256-verified module
  trust, capability-checked syscalls, checkpoint/rollback, and an audited
  tamper response. The bare-metal path is `bootstrap/stage0/oskernel.{S,c}`
  (multiboot stub: 32-bit entry, long-mode switch, identity paging,
  `.incbin` of the JIT blob; isa-debug-exit status port) via
  `make kernel-image` / `make qemu` on hosts with QEMU; upstream's
  monolithic `examples/os_kernel.tech` demo was removed and is superseded
  by `kernel/`.
- AArch64/RISC-V JIT backends reject peek/poke/ports (v1; x86-only I/O).

## Verified implementation semantics

The following behaviors are part of the language contract — each one was
root-caused against the reference implementation (`compiler.tech` +
`vm.c`) and is exercised by the test battery. Code generators (the MCP
passes, the NL frontend) rely on them.

1. **Void builtins are statements, not expressions.** `save`, `print`,
   `poke`, `port_out`, `buf_store`, `set_store`, `field_store`,
   `buf_store_f`, `lock`, `unlock`, `fence` push no value. Using one in an
   expression (e.g. `DECL x = save(a, b)`) silently miscompiles.
2. **Division.** `/` always yields float; `////` is integer floor division;
   `%` is C-style truncating remainder. Pass 3's constant folder never
   folds `/`.
3. **FLOW ranges.** `FLOW ...[a..b]` executes `b - a` iterations with `$i`
   starting at **0**, not at `a`; `[a..a]` runs once. Frontends offset-loop
   bodies with `($i + a)` when they need the source range's values.
4. **Typed buffers are globals.** A local `buf<N, T>` DECL faults the C
   machine; declare typed buffers at global scope. Untyped `buf<>` locals
   work. **A parameter's declared element type decides its stride** — a
   `buf<>` parameter reads byte-wise even when passed a `buf<N, int<64>>`;
   declare element types in signatures (size N is unchecked).
5. **Atomics address space.** `atomic_*`/`lock`/`fence` operate on
   addresses `0..4095`, a slot space separate from globals (which start at
   4096, 8 bytes per DECL in declaration order). Read a slot back with
   `atomic_add(slot, 0)`.
6. **IMPORT is single-level.** Nested imports are not reprocessed; modules
   must be self-contained. For multi-level projects use
   `./techc link main.tech out.tech` (the static linker in
   `mcp/link.tech`), which flattens the dependency graph (dedupe + cycle
   detection) into one compilable file.
7. **Single-pass compiler: no forward function references.** Recursion
   cycles are broken with runtime trampolines:
   `call_fn(fn_id("name"), arg)` (builtins 41/52) — the mechanism behind
   `ASYNC` stepping and `kernel/core.tech`.
8. **OUT stream.** `YIELD` values are printed only at clean exit (lost on
   crash — use `save()` checkpoints when debugging); strings print quoted;
   bare `print` goes to a separate unquoted buffer. Program arguments after
   the `.tbc` path are visible via `pargc`/`arg(i)`.
9. **Bare `RETURN` compiles only as a function body's final statement.** A
   valueless `RETURN` followed by further statements, or nested in
   `IF`/`WHILE`, makes the compiler silently emit a 0-byte `.tbc`.
   Valued `RETURN expr` is legal anywhere. (Discovered by prefix/line
   bisection while linking the UNVM emit module.)
10. **`str<>` values do not support byte indexing** (`s[i]` reads 0). All
    byte-level string work (emitters, parsers) routes through `strbuf`
    buffers, where indexing is byte-accurate.
11. **Buffer builtins carry an explicit stride**:
    `buf_load(b, idx, stride)`, `buf_load_f(b, idx, stride)`,
    `buf_store(b, idx, stride, val)`, `buf_store_f(b, idx, stride, val)`.
    Global typed buffers declared with `= null` auto-materialize; typed or
    sized buffer LOCALS do not — locals are built with `strbuf("")`,
    `load()`, or `data<>` fields. The legal int-bits -> double bridge is a
    global `buf<N, int<64>>` written via `[]` and read with `buf_load_f`.
12. **`\\` in string literals is an escape leader.** Source text meant for
    LaTeX-style parsers must double it: `"\\frac{...}"`; a lone `\f`
    degrades to the character `f`.
13. **IMPORT of a missing file yields a silent 0-byte compile** (no
    diagnostic emitted). Multi-level projects use `./techc link`
    (flattening + dedupe + cycle detection) rather than nested IMPORTs.
