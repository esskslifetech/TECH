# TECH Language Specification (core language)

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
- `stdlib/async.tech` provides `coro_run_all(fids, sts, n)`, a
  round-robin scheduler that drives any number of tasks to completion.

## META directives

```
META @optimize(pattern:matmul)          hint which pattern to look for
META @optimize(pattern:convolution, kernel:gaussian_5x5)
META @elim(safe | strict | none)        dead-code elimination mode
META @known(pattern:fibonacci)
```

`@elim(safe)` is semantics-preserving. `@elim(strict)` additionally drops
unused stores and pure calls. `@elim(none)` disables elimination.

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
  RAM array and a 256-byte fake port array — deterministic and safe
  (`poke_test.tech`).
- The **JIT (arch 1)** emits real `mov [addr],rax` / `mov rax,[addr]` and
  `in al,dx` / `out dx,al` — this is how the TECH OS kernel talks to VGA
  (0xB8000) and the COM1 UART (0x3F8) on bare metal.
- **TECH OS** (`examples/os_kernel.tech`): the whole kernel is .tech,
  compiled by the compiler and JIT, then booted under QEMU by
  `bootstrap/stage0/oskernel.{S,c}` (flat multiboot raw image: header,
  32-bit entry, long-mode switch, identity paging, `.incbin` of the JIT
  blob). The kernel writes the VGA banner, drives COM1 through
  `port_out`, runs a 10M-iteration stress loop, and reports via the OUT
  stream; its last OUT value is the exit status (written to the
  isa-debug-exit port by the stub → QEMU exit 85).
- AArch64/RISC-V JIT backends reject peek/poke/ports (v1; x86-only I/O).
