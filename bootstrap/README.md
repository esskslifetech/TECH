# bootstrap/ — the TECH toolchain, in .tech

TECH's compiler and VM are written in TECH. The only non-.tech component
is the C machine that interprets `.tbc` — the "CPU".

```
stage0 (C seed)  ->  compiler.tech  ->  s1  ->  s2  ->  s3
   compiles the        the compiler        self-compiles, fixed point
   .tech compiler      written in TECH
```

```
vm.c (C machine)  ->  vm.tbc  ->  output
   interprets .tbc     the VM, written in TECH (compiled by the .tech compiler)
```

## Verify

```bash
make test            # or: ./techc selfcheck   or: python3 bootstrap/verify_bootstrap.py
```

Checks:
1. `sha256(s1) == sha256(s2) == sha256(s3)` — deterministic
   self-compilation (all `3bd0ad01…`);
2. every S1 test compiles byte-identically through the .tech compiler and
   the C seed;
3. every test runs correctly on the .tech VM.

## Layout

| path | role | language |
|------|------|----------|
| `stage0/compiler.c` | C seed: compiles the .tech compiler | C |
| `stage0/vm.c` | the machine: interprets `.tbc` | C |
| `stage1/compiler.tech` | the compiler | TECH |
| `stage1/vm.tech` | the VM | TECH |
| `s1/*.tech` | bootstrap test programs | TECH |
| `verify_bootstrap.py` | chain verification harness | Python (driver only) |

See `docs/BOOTSTRAP.md` for the full story.
