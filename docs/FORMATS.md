# TECH Bytecode & Binary Formats

## Bytecode ISA (.tbc)

52 base instructions (per the architecture plan) + 7 documented extensions:

| Category | Instructions |
|----------|--------------|
| Stack (8) | PUSH POP DUP SWAP ROT OVER DROP NIP |
| Arithmetic (10) | ADD SUB MUL DIV MOD POW SQRT NEG INC DEC |
| Bitwise (8) | AND OR XOR NOT SHL SHR SAR ROL |
| Comparison (6) | EQ NEQ LT GT LTE GTE |
| Control (8) | JMP JZ JNZ CALL RET LOOP BREAK CONTINUE |
| Memory (6) | LOAD STORE LOAD_IND STORE_IND ALLOC FREE |
| Pattern (3) | DEF_PATTERN CALL_PATTERN EXPAND_PATTERN |
| I/O (2) | IN OUT |
| Meta (1) | NOP |
| **Extensions (7)** | **HALT LOOPINIT ILOAD BNOT IDIV LAND LOR** |

* `HALT` — terminate (a program's final instruction).
* `LOOPINIT` / `ILOAD <depth>` / `LOOP <addr>` — counted runtime loops
  (depth 0 = innermost; nested loops keep per-dimension counters).
* `BNOT` — bitwise not (the plan's NOT is logical).
* `IDIV` — integer floor division (`////`).
* `LAND` / `LOR` — logical and/or (`&&`, `||`).

## Encoding

Variable-length instructions:

* `PUSH` of a small literal (`0..15`): **one byte** `0xF0 | value`.
* Branch targets (`JMP JZ JNZ LOOP BREAK CONTINUE`): opcode + fixed 4-byte
  little-endian **instruction index** (the VM's `ip` is an instruction index).
* Everything else: opcode byte + LEB128 varint operands.

`PUSH` in long form carries a **constant-pool index**; the pool deduplicates
int/float/str/bool/null literals.

## .tbc container

```
16-byte header:  "TECH" + version u16 + flags u16 + CRC-32 u32 + reserved u32
body:  meta-section | constant pool | symbol table | code | pattern table
       (each length-prefixed with a varint)
```

## .techbin binary

```
32-byte header:  "TECHBIN\0" + version u16 + arch u16 + flags u32
                 + entry u64 + section count u16 + reserved
sections:  .meta (length + bytes) | .tbc (length + bytes)
           | .native (length + [glob-count u64][x86-64 code])
```

`arch`: 0 = TECH native VM, 1 = x86-64 (implemented), 2 = ARM64,
3 = RISC-V.

**Implemented (D4):** `bootstrap/stage0/jit.c` emits three backends from the
same instruction stream and type stack:

- `arch 1` (x86-64, SysV): integers + floats + user calls + `sqrt`; objects,
  builtins and buffers fall back to the interpreter.
- `arch 2` (AArch64, AAPCS64): same coverage as arch 1.
- `arch 3` (RISC-V 64, RV64GC): same coverage as arch 1.

All three produce byte-identical `OUT` streams for the supported op set
(verified under `qemu-user` for `bench_int`, `fn_test`, `f_test`,
`match_test`). The generated function is
`void f(int64_t *stack, int64_t *out, int64_t *outn, int64_t *glob,
uint8_t *flags)` (target C ABI), so the blob is directly callable from C.
The RISC-V backend appends an 8-byte literal pool after the code for
64-bit constants (PC-relative `auipc`/`ld`).

Produce with `./techc native <file.tech> -o out.techbin` (arch 1) or
`./techc cross <file.tech> --arch 2|3 -o out.techbin`; run arch-1 blobs
with `./techc runbin out.techbin` and arch-2/3 blobs with the
cross-compiled runner `bootstrap/stage0/runblob.c` under `qemu-aarch64` /
`qemu-riscv64`.

## Packaged binary (TECHPKG trailer)

A **TECHPKG** is a self-extracting standalone native binary: the C machine
with a `.tbc` payload appended, plus a two-field trailer so the runtime can
find it:

```
[ machine runtime bytes        ]  bootstrap/stage0/vm, unmodified base
[ .tbc payload                 ]  the compiled program (container above)
[ payload length — u64 LE      ]
[ "TECHPKG\0" — 8-byte magic   ]  trailer is read from END of file
```

Produce with `./techc package file.tech -o app`; run as `./app` (no VM on
the command line). When the machine starts with **no program argument** it
reads its own executable (`/proc/self/exe`), checks for the magic at the
tail, and executes the embedded `.tbc`; with an argument it behaves exactly
like the plain interpreter, so old flows (`vm file.tbc`) are unaffected.
Any extra command-line arguments after the binary's own name are still
forwarded to the program via `pargc`/`arg(i)`.

This is the Phase-C delivery vehicle: it eliminates the separate VM
*invocation* from the distribution path today, while
`docs/BOOTSTRAP_EVOLUTION.md` tracks replacing the embedded C runtime
itself (golden-seed chain, JIT builtin runtime).

## Pattern table

Each entry: `name`, `params` (a self-describing value encoding: null / bool /
int / float / string / container tuple / list), and `semantic_ops` — the
number of primitive operations the pattern represents (matmul = `5·M·N·K`).

Implemented (in .tech): the compiler recognizes the **matmul** shape
(`semantic ops 5·N³`) and the **conv** shape (`2·OH·OW·K²`), emits one
pattern-table entry each plus a `CALL_PATTERN` instruction; both VMs
execute them natively. Runtime encoding: `[count]` then per entry
`[name-len][name][semantic-ops]`.

## Metadata compression

Metadata object: source hash, compiler version, timestamp, type signatures,
expansion records, pattern registry, optimization log, flags.

Implemented in .tech (see `stdlib/compress.tech`): LZSS with a 255-byte
window, greedy longest match, token format `0x00..0x7F` literal,
`0x80|(len-3)` match + 1-byte distance, `0x90` escape. The compiler
compresses the metadata section when it helps and sets header flag bit 0
(raw metadata is kept when smaller). Round-trip verified.

Planned stages (docs from the architecture; the compressor is honest
about whichever redundancy is present):

1. **String table + delta encoding** — every distinct string stored once;
   consecutive strings share prefix/suffix deltas.
2. **Schema folding** — repeated dict structures encode keys once.
3. **Delta integer lists** — varint diffs instead of absolute values.
4. **Bit-packing** — boolean flag lists become bit arrays.
5. **Self-describing LZSS** — 4 KB window, 3..18-byte matches, with an
   escape for high-bit literals. The dictionary is the data itself.

Measured on real compilations: ~1.3–1.8× on small metadata, >10× on
redundant metadata (the plan's ~1000:1 figure applies to highly repetitive
records; the compressor is honest about whatever redundancy is actually
present).

## S1 opcode extensions (61-68)

Beyond the base ISA, the machine adds the S1 concurrency opcodes:

| op | name | stack effect |
|----|------|--------------|
| 61 | ATOMIC_ADD | `(addr, delta) -> old` |
| 62 | ATOMIC_CAS | `(addr, expected, new) -> old` |
| 63 | FENCE | — |
| 64 | LOCK | `(addr) ->` spinlock acquire |
| 65 | UNLOCK | `(addr) ->` release |
| 66 | THREAD | `(count) ->` fork/join body to THREAD_END |
| 67 | THREAD_END | boundary marker (never executed) |
| 68 | THREAD_ID | `-> tid` (0 outside a thread) |

All are stack-based (no operands). THREAD bodies are instruction ranges
terminated by THREAD_END; the C machine runs them on pthreads with private
per-thread state (operand stack, frames, OUT buffer) sharing the globals;
vm.tech runs them serially. Native backends reject 61-68.

## S5 opcode extensions (69-72)

| op | name | stack effect | JIT |
|----|------|--------------|-----|
| 69 | PEEK | `(addr) -> val` | x86-64: `mov rax,[rax]` |
| 70 | POKE | `(addr, val) ->` | x86-64: `mov [r10],rax` |
| 71 | PORT_IN | `(port) -> byte` | x86-64: `in al,dx` |
| 72 | PORT_OUT | `(port, byte) ->` | x86-64: `out dx,al` |

Interpreters model PEEK/POKE/PORT_* on fake RAM/port arrays (deterministic);
the x86-64 JIT emits real instructions so the TECH OS kernel can drive
hardware (VGA text buffer, COM1 UART, isa-debug-exit). The port ops save
rdx (the runner's outn pointer) on the C stack — r11 is the locals base.
