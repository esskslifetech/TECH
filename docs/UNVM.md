# UNVM — A New Communication Paradigm with Machines: Execution Status

This document maps the UNVM plan to what was actually built, and how it is
verified. Everything runs on the repo's real self-hosting toolchain. Run the
whole battery:

```
make test-unvm          # 25 suites, 154 machine-verified certificates
make test-all           # evolution plan + unvm plan together
```

## Status legend

- **WORKING** — implemented in pure `.tech` and verified by deterministic
  tests with sha256-chained certificates (`unvm/verification/certificates.tech`).
- **MODELED** — implemented against the machine's documented device models
  (fake RAM/ports, GPU model, statevector simulator): same code path and API
  as the real substrate, deterministic, machine-verified. This is the repo's
  own convention for substrate-bound features.
- **FRONTIER-SPEC** — formally specified interface with an exploratory toy
  core, honestly labeled; the plan itself marks these as speculative.
- **BLOCKED-GAP** — requires external hardware/toolchains absent from this
  environment (CUDA, Vivado/iverilog, IBM Quantum, QEMU): bounded below.

## Layer 3 — Universal Computation Graph (UCG)  [U1.1/U1.2/U7/U8 — WORKING]

`unvm/ucg/core.tech`

- Node SoA: id, 19 op kinds (const, arith, pow, transcendentals, min/max,
  bridge, rand, and op 18 `fma` — written only by the Level-3 fusion
  engine), domain tag, type tag, **effects bitmask (U1)**, input edges
  with **bridge-consent flags (U6)**, cached value, evaluation counters
  (PGO hook, U2.8).
- **U1.2 types**: extensible registry (family + dimension + M/L/T unit
  exponents); `ucg_check()` enforces U2 (family/dim compatibility; scalar
  broadcasting) and U6 (cross-domain edges only through explicit bridges).
  Suite: `make test-ucg` — a cross-domain edge is rejected (1 error) and
  passes with a bridge.
- **U7**: seeded xorshift64 is the only randomness; same seed → bit-identical.
- **U8**: canonical serialization, sha256 provenance digest, save/load with
  digest-equal round trip and float-const restoration.
- **U1.3 lowering** (`unvm/ucg/lower.tech`): UCG → `.tech` source emission.
  The Makefile test emits a program, compiles it with the real
  `compiler.tech`, and runs it: UCG-eval `55750000` == CPU result `55750000`,
  bit-exact. **This is the UCG → TECH → .tbc → CPU proof.**

## Layer 0 — Verification & Trust  [V0.3/V0.5 — WORKING; V0.1 — core form; V0.4 — GAP]

`unvm/verification/certificates.tech`

- Every cert call logs `|seq:tag:measured:expect:tol:pass|` into a
  **sha256 hash chain** (extends the kernel audit pattern); `cert_verify()`
  replays the ring. The tamper suite flips one payload byte and the chain
  diverges (`make test-certificates` → honest 1, tampered 0, fresh 1).
- **V0.3 cross-substrate**: CPU vs GPU-model, 1024-element map, 0 mismatches
  (`make test-substrate`).
- **V0.2 — WORKING**: `unvm/verification/interval.tech` propagates rigorous
  [lo,hi] intervals through every UCG op (U3 uncertainty contract),
  including op 18 `fma` written by the Level-3 fusion engine; certifies
  containment of true values and exact widths, and detects catastrophic
  cancellation via the w/(|v|+w) collapse criterion (`make test-interval`;
  fused-graph containment also certified by `make test-fuse`).
- V0.1 contract propagation: UCG nodes carry contracts via type + bounds
  metadata (basic form verified); fuller algebras — future.
- V0.4 Lean4/Coq emission — BLOCKED-GAP (no proof toolchain in environment).

## Layer 2 — Domain engines (built and verified)

| Engine | Module | Verification | Status |
|--------|--------|-------------|--------|
| Scientific linalg | `unvm/engines/scientific/linalg.tech` | matmul, Gaussian solve → (1,2,3), eigen → 3.0 | WORKING |
| Scientific ODE | `unvm/engines/scientific/ode.tech` | RK4: y'=y → e; oscillator → sin(π/2)=1 | WORKING |
| Scientific PDE | `unvm/engines/scientific/pde.tech` | heat mode decay vs `exp(-π²t)` manufactured solution | WORKING |
| Math symbolic | `unvm/engines/math/symbolic.tech` | d/dx(x³ sin x) at 2 = 7.582392; chain/product/pow rules; simplify | WORKING |
| Signal | `unvm/engines/signal/dsp.tech` | radix-2 FFT ≡ DFT; impulse/tone spectra; Parseval | WORKING |
| AI/ML | `unvm/engines/ai/autodiff.tech` | reverse-mode grads exact (24, 9); GD converges to normal equations (w=3,b=7) | WORKING |
| Chemical | `unvm/engines/chemical/md.tech` | LJ MD energy drift, momentum conservation | WORKING |
| Physics | `unvm/engines/physics/nbody.tech` | orbit: E/L conserved, phase vs analytic | WORKING |
| Bio | `unvm/engines/bio/sequence.tech` | Smith-Waterman exact scores | WORKING |
| Mechanical | `unvm/engines/mechanical/fea.tech` | 1D bar FEA vs analytical u=(3,6,9), energy 13.5 | WORKING |
| Robotics | `unvm/engines/robotics/kinematics.tech` | FK/IK/FK round-trip, Jacobian det | WORKING |
| Frontier (temporal) | `unvm/engines/frontier/causal_sets.tech` | causal pairs, longest chain, seeded determinism | FRONTIER-SPEC |
| OS | `kernel/core.tech`, `kernel/mm.tech` … | RR/EDF scheduler, mempool — see kernel suite | WORKING (pre-existing) |
| Network/Distributed | `stdlib/distributed.tech` | 2 real TCP nodes == closed form | WORKING (2-node; N-node same protocol) |
| Chemical QC, Physics plasma/GR, Bio protein/genomic, Mech CFD/topo-opt, AI generative/RL/vision, Robotics perception/planning/sim, Signal comms/radar | — | — | BLOCKED-GAP (scope/timeline of the plan; cores above are the extension points) |

## Layer 1 — Execution substrates

| Substrate | Module / path | Status |
|-----------|--------------|--------|
| CPU (multi-arch) | compiler.tech → .tbc → C machine; jit.c 3-arch | WORKING (pre-existing) |
| GPU (SIMT) | `stdlib/gpu.tech` device model; cross-substrate suite | MODELED (CUDA/SPIR-V emission = BLOCKED-GAP) |
| **Quantum (qubit)** | `unvm/substrates/quantum.tech` — full statevector sim ≤ 8 qubits: H X Z S Rz CNOT CZ, exact probabilities + seeded sampling. Bell ½-½ + parity 1, HZH = X, GHZ(3), Grover p=1, sin²-kickback, seeded reproducibility | **WORKING (as a simulator substrate; real QPU = BLOCKED-GAP)** |
| Distributed (TCP) | `stdlib/distributed.tech` + u3 classification | WORKING — extended to N nodes: `make test-dist3` runs 3 nodes (parametrized coordinator) |
| FPGA (spatial) | `ss_classify` → tag 3 routing decision | MODELED (Verilog emission + sim = BLOCKED-GAP: no iverilog/Vivado) |
| Edge/MCU | `unvm/substrates/edge_codegen.tech` — UCG → freestanding C | **WORKING**: U3.4 proven in-environment: emitted C compiled by gcc runs bit-exact (3750000 == ucg_eval), `make test-edge` |
| Neuromorphic (spiking) | `unvm/substrates/neuromorphic.tech` — LIF neurons, refractory, ISI monotonicity | **WORKING (simulation substrate)** — `make test-neuro`: 10 spikes @I=1.2, 17 @I=1.6, refractory gap 23ms exact |
| Analog / Optical | — | FRONTIER-SPEC (per plan timeline) |
| Substrate selection (U3.10) | `unvm/substrates/select.tech` | WORKING — plan's own rules, 6/6 routing decisions certified; U4 data-movement cost per contract U4 |
| Quantum algorithms (frontier-adjacent) | `unvm/engines/quantum/qaoa.tech` — p=1 QAOA on K3 max-cut, exact statevector objectives | **WORKING** — `make test-qaoa`: baseline 1.500, sweep optimum 1.920 at β=π/8, max-cut mass 96.0%, deterministic rerun |
| Quantum algorithm: VQE | `unvm/engines/quantum/vqe.tech` — full variational loop on H = −Z0Z1−X0−X1: Ry⊗Ry–CNOT–Ry⊗Ry ansatz (Ry built from Rz+H only), exact-amplitude energies, deterministic grid + pattern-search optimizer | **WORKING** — `make test-vqe`: optimum lands on the analytic ground −√5 = −2.236 (ansatz contains the ground state), 1020 classical evals, rerun bit-identical |
| Quantum algorithm: Bernstein-Vazirani | `unvm/engines/quantum/bv.tech` — 4 data qubits + ancilla, oracle by CNOT set | **WORKING** — `make test-bv`: hidden string recovered exactly with ONE oracle query (vs 4 classical), per-bit read probabilities certified exactly 0/1, ancilla residue-free at \|−⟩ (p = 1/2 exact) |
| Quantum algorithm: larger QAOA | `unvm/engines/quantum/qaoa_ring.tech` — generic edge-list p=1 QAOA; ring C5 on 5 qubits | **WORKING** — `make test-qaoa-ring`: uniform baseline 2.5 exact, sweep optimum 3.750 at β=3π/8 γ=π/8, 87.9% max-cut mass, deterministic rerun |

## Layer 4 — Intent Engine

| Item | Module | Status |
|------|--------|--------|
| U1.7 math notation → UCG | `unvm/intent/math_parse.tech` — infix + LaTeX subset (`\frac`, `\sqrt`, `^{}`), names bound to graph consts, parens/unary via runtime trampolines | WORKING — `make test-intent`: `\frac{1}{4} + x^{2}` at x=3 → 9250 µ |
| U4.5 thought patterns | `unvm/intent/thought_patterns.tech` — `sweep x from A to B compute E`, `evaluate E for x = A`, `sum x from A to B of E` → solver-template UCG | WORKING — sweep→(1000,4000,9000,16000), sum→55000 |
| Natural language (NL-Speak) | `nlp/*` (evolution plan) → reused | WORKING (pre-existing; UNVM conversational subset = PARTIAL — single-shot forms in thought_patterns) |
| Visual/spatial parsing | — | FRONTIER-SPEC |

## Layer 3 optimization passes — `unvm/ucg/optimize.tech` + `unvm/ucg/fuse.tech`  [WORKING]

`make test-ucg-opt`, `make test-fuse`, and `make test-hoist` certify every
pass is semantics-preserving:

- **Level 1 — constant folding**: `(2.5+1.5)×rand` folds exactly one node to
  a cached const (4.0), effectful `rand` never folded. `fma` folds like
  any pure arithmetic node.
- **Level 1 — CSE**: duplicate subtree `(a+b)` merges 3 nodes; post-CSE
  evaluation is bit-identical; dead accounting via descending liveness
  sweep counts the merged nodes exactly (3).
- **Level 1 — loop-invariant hoisting** (`test-hoist`): a node is
  re-evaluation-invariant iff effect-free with invariant ancestors.
  `ui_mark` classifies the prefix; `ucg_eval_hoisted` recomputes only the
  non-invariant nodes — bit-exact under re-seeding (rand stream order
  untouched), 5/5 invariants hoisted per evaluation, hit-counters prove
  the invariant subtree is computed exactly once while the rand node's
  counter advances.
- **Physical graph compaction** (`uo_compact`): real dead-node removal,
  not accounting. Kahn-ordered re-id — rewrite rules legitimately create
  forward edges (X0's broadcast clone is consumed by an older node), so
  compaction restores both invariants (dense edges, topological order);
  after it, the U8 serialize→load→digest round trip is equal again, which
  the suite proves on a post-rewrite graph.
- **Level 3 — cross-domain rewrite/fusion engine** (`test-fuse`, closes
  the item previously bounded as the honest next step): guarded pattern
  rules with a terminating fixpoint (`uf_run`), each firing counted and
  certified bit-exact:
  - **X0** constant domain broadcast: bridge-of-const retires, the const
    is cloned into the target domain/type (constants are universal, no
    U6 consent needed);
  - **X1** `add(mul(x,y), z)` → single `fma(x,y,z)` node — including when
    `z` is a bridge node: cross-domain computation fused with explicit
    consent, the defining Level-3 pattern;
  - **X2** multiplication by exact 1.0 bypassed.
  On the suite graph the fixpoint fires exactly 3 rewrites, evaluation
  stays at 70000 through rules→compaction→serialize→load→re-eval,
  `ucg_check()` stays 0, and V0.2 interval uncertainty propagates
  rigorously through the fused node ([69.95, 70.05], width 0.1).
- **Level 2 — spectral_optim**: `conv_method(n,k)` follows the `n·k` vs
  `6·n·log2n` cost rule ((64,3)→direct, (1024,64)→FFT); FFT circular
  convolution ≡ direct convolution to 2 milli over 64 taps.
- **Level 2 — linalg_optim**: Strassen 2×2 reduces 8 multiplies to 7 with
  a result identical to naive within 0 tolerance (integer-bound case).

## Machine contracts discovered during UNVM execution

Codified alongside the evolution plan's ten (see `docs/LANGUAGE.md`,
"Verified implementation semantics"):

11. **Bare `RETURN` compiles only as the final statement of a function
    body.** A valueless `RETURN` followed by any statement, or nested in
    `IF`/`WHILE`, makes the compiler silently emit a 0-byte `.tbc`
    (found via prefix/line bisection). Valued `RETURN expr` works anywhere.
12. **`str<>` values do not support byte indexing** (`s[i]` → 0); byte-level
    string work goes through `strbuf(s)` buffers (indexing works there).
13. **Buffer builtins take an explicit stride**: `buf_load(b, idx, stride)`,
    `buf_store(b, idx, stride, val)`; the suffix summary in EVOLUTION.md's
    contract list had the store arg order documented from kernel usage in
    statement form — this is now precise. `null` typed global buffers
    auto-materialize; sized `buf<N>` locals stay null (used deliberately
    for `strbuf`-style locals).
14. **`\` in string literals is an escape leader**: write `\frac` sources as
    `"\\frac{...}"` (`\f` alone degrades to `f`). LaTeX parsers use byte 92.
15. **IMPORT of a missing file = silent 0-byte compile** (no diagnostic).
    `techc link` remains the multi-level escape hatch (flattening + dedupe).

## Honest register

- Quantum substrate is a **simulator** (real-statevector arithmetic,
  computational-basis gates); hardware transpilation (IBM/IonQ) is
  BLOCKED-GAP. Grover N=4 is exact to theory;
  the suite pins error bounds per gate set.
- GPU is the device **model**; kernel-launch API identical to a real one.
- Domain matrix marks large engines (DFT, MP2, DNS turbulence, transformer
  training) as BLOCKED-GAP: they are scope items of the plan's 24-month
  timeline, not sandbox artifacts. The cores that DO exist are real,
  tested algorithms — not stubs — and are the documented extension points.
- `make test-unvm` is the single command that reproduces every number in
  this document.
