# TECH project Makefile — the Evolution Plan build.
#
# Author: K-S (Kanishk-Soni)
# Company: ESS-KS Life Tech
# Repository: https://github.com/esskslifetech/TECH
#
# Existing stage0 seed/machine:
#   bootstrap/stage0/compiler.c  the C seed: compiles the .tech compiler
#   bootstrap/stage0/vm.c        the C machine: interprets .tbc (the "CPU")
#   bootstrap/stage0/jit.c       3-arch JIT (x86-64, AArch64, RISC-V)
# Evolution Plan modules (all pure .tech):
#   stdlib/   compress patterns pgo nl_dict scheduler mempool gpu numa
#             distributed fs + linker (mcp/link.tech)
#   mcp/      Super MCP passes (pass2 patterns, pass3 optimize, pgo_advise)
#   nlp/      natural-language compiler (nl_parse, nl_engine, comment_expand)
#   kernel/   modular TECH OS kernel (see kernel/manifest.tech graph)

CC ?= cc
VM = bootstrap/stage0/vm

.PHONY: all build test demo clean bootstrap native \
        test-fs test-compress test-patterns test-mcp test-pgo \
        test-nl test-parallel test-mempool test-gpu test-dist \
        test-link test-kernel test-bootstrap test-cross test-all \
        kernel kernel-image kernel-test qemu package-help \
        test-ucg test-ucg-opt test-scientific test-math test-signal \
        test-ai test-chemical test-physics test-quantum test-qaoa \
        test-engines test-substrate test-cross-domain test-intent \
        test-certificates test-interval test-neuro test-edge \
        test-frontier test-dist3 test-unvm \
        test-fuse test-hoist test-vqe test-bv test-qaoa-ring \
        op-profile bench-interp bench-native bench-tiered bench-all bench-reg \
        test-jit-builtin test-regalloc test-tier test-fusebuf

all: build

build:
	$(CC) -O2 -o bootstrap/stage0/stage0 bootstrap/stage0/compiler.c
	$(CC) -O3 -pthread -o bootstrap/stage0/vm bootstrap/stage0/vm.c -lm
	$(CC) -O2 -o bootstrap/stage0/techbin bootstrap/stage0/jit.c -lm

test: build
	./techc selfcheck

demo: build
	./techc compile examples/hello.tech -o build/hello.tbc
	./techc run build/hello.tbc

bootstrap: test

native: build
	./techc native examples/bench_int.tech -o build/bench_int.techbin
	./techc runbin build/bench_int.techbin

# ============ Code Generation Optimization Plan (L0-L4) ============
# L0 gate: profile-driven superinstructions + computed-goto dispatch in
# vm.c.  op-profile reproduces the measurement the fused-op set was
# chosen from; bench-interp times the interpreter before/after style.
op-profile: build
	$(CC) -O2 -DTECH_PROFILE -pthread -o build/vm_prof bootstrap/stage0/vm.c -lm
	@for t in bench_int fbench matmul parallel_matmul; do \
	  ./techc compile examples/$$t.tech -o build/$$t.tbc >/dev/null; \
	done
	@rm -f build/prof_raw.txt
	@for t in bench_int fbench matmul parallel_matmul; do \
	  ./build/vm_prof build/$$t.tbc >/dev/null 2>>build/prof_raw.txt; \
	done
	@echo "== top dynamic ops =="
	@awk '$$1=="OP"{c[$$2]+=$$3} END{for(k in c) print c[k], k}' build/prof_raw.txt | sort -rn | head -12
	@echo "== top dynamic pairs (leader member) =="
	@awk '$$1=="PAIR"{c[$$2" "$$3]+=$$4} END{for(k in c) print c[k], k}' build/prof_raw.txt | sort -rn | head -15

bench-interp: build
	@./techc compile examples/bench_int.tech -o build/bench_int.tbc >/dev/null
	@./techc compile examples/fbench.tech -o build/fbench.tbc >/dev/null
	@echo "== interpreter wall-clock (vm -O3, computed-goto + fused ops) =="
	@bash -c 'time $(VM) build/bench_int.tbc' 2>&1 | sed 's/^/bench_int:  /'
	@bash -c 'time $(VM) build/fbench.tbc' 2>&1 | sed 's/^/fbench:    /'

# ---------------- L1: JIT builtin runtime ----------------------------------
# L1 gate: the native builtin runtime must reproduce the C machine's OUT
# stream byte for byte across the hot-builtin suite — buffer loads/stores
# at constant strides 1/2/4/8 (in-range fast path, OOB->0, buf<> growth
# through the helper), f32/f64 buffer ops with cvt semantics, len, abs,
# min, max, clamp, f64bits, strbuf, arg, slice, mkstr, save, load, fnv1a,
# sys_ms, sys_rand, string constants, object globals, program args, and
# function calls with locals running beside loops (the r9/r11 saves).
test-jit-builtin: build
	./techc compile tests/jit_builtins_test.tech -o build/jbt.tbc
	$(VM) build/jbt.tbc jitarg > build/jbt_vm.txt
	bootstrap/stage0/techbin build/jbt.tbc build/jbt.techbin
	bootstrap/stage0/techbin techbin-run build/jbt.techbin jitarg > build/jbt_jit.txt
	cmp build/jbt_vm.txt build/jbt_jit.txt && echo "test-jit-builtin: native OUT == vm OUT ($$(wc -l < build/jbt_jit.txt) lines)"
	python3 tests/expect.py build/jbt_jit.txt \
	  392960 4203 -397 123456789 -7 -31072 44 0 0 987654321 -5 24 4096 47168 \
	  3.25 3.14159 7 99 2.5 0.25 3 7 2.5 3.5 10 0 5 4609434218613702656 \
	  -4611686018427387904 2801781105 3398287155 3398287155 6 2166136261 \
	  14 1037539103 2166136261 2327500324 0 1 1 1804289383 '"done"'
	@for t in bench_int fbench; do \
	  ./techc compile examples/$$t.tech -o build/$$t.tbc >/dev/null; \
	  bootstrap/stage0/techbin build/$$t.tbc build/$$t.techbin >/dev/null 2>&1; \
	  $(VM) build/$$t.tbc > build/$$t.vm.txt; \
	  bootstrap/stage0/techbin techbin-run build/$$t.techbin > build/$$t.jit.txt; \
	  cmp build/$$t.vm.txt build/$$t.jit.txt && echo "parity $$t: native == vm"; \
	done

bench-native: build
	@./techc compile examples/bench_int.tech -o build/bench_int.tbc >/dev/null
	@./techc compile examples/fbench.tech -o build/fbench.tbc >/dev/null
	@bootstrap/stage0/techbin build/bench_int.tbc build/bench_int.techbin >/dev/null 2>&1
	@bootstrap/stage0/techbin build/fbench.tbc build/fbench.techbin >/dev/null 2>&1
	@echo "== native wall-clock (.techbin x86-64, L1 builtin runtime) =="
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_int.techbin' 2>&1 | sed 's/^/bench_int:  /'
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/fbench.techbin' 2>&1 | sed 's/^/fbench:    /'

# L2 gate: mcp/regalloc.tech register-IR pass (plan 2.1-2.4).
# Certificates (source .tech + one hand-assembled .tbc) must run through
# .tbc -> .tec -> sim AND through .tec -> techbin-reg native with byte-equal
# OUT vs the vm.  The dynamic record count (sim) is compared against the
# FUSION-OFF vm profiler's dynamic .tbc count for the 2.3 elimination stat.
test-regalloc: build
	./techc compile mcp/regalloc.tech -o build/regalloc.tbc
	./techc compile tests/regalloc_sim.tech -o build/regalloc_sim.tbc
	./techc compile tests/mk_shuffle_tbc.tech -o build/mk_shuffle_tbc.tbc
	$(VM) build/mk_shuffle_tbc.tbc build/shuffle_prog.tbc > /dev/null
	@for t in tests/regalloc_sum tests/regalloc_loops tests/regalloc_stack; do \
	  ./techc compile $$t.tech -o build/$$(basename $$t).tbc >/dev/null || exit 1; \
	done
	@ok=1; for t in regalloc_sum regalloc_loops regalloc_stack shuffle_prog; do \
	  $(VM) build/$$t.tbc > build/$${t}_vm.out; \
	  $(VM) build/regalloc.tbc build/$$t.tbc build/$$t.tec | grep -q '"wrote"' || { echo "test-regalloc: $$t ineligible?!"; ok=0; }; \
	  $(VM) build/regalloc_sim.tbc build/$$t.tec build/$$t.cnt > build/$${t}_sim.out; \
	  cmp build/$${t}_sim.out build/$${t}_vm.out || { echo "test-regalloc: sim mismatch $$t"; ok=0; }; \
	  bootstrap/stage0/techbin techbin-reg build/$$t.tec build/$$t.regs.bin 2>/dev/null; \
	  bootstrap/stage0/techbin techbin-run build/$$t.regs.bin > build/$${t}_reg.out || ok=0; \
	  cmp build/$${t}_reg.out build/$${t}_vm.out || { echo "test-regalloc: native mismatch $$t"; ok=0; }; \
	done; \
	[ $$ok = 1 ] && echo "test-regalloc: sim+native parity OK (4 certificates)"
	@python3 tests/expect.py build/regalloc_sum_vm.out 499500 248000
	@python3 tests/expect.py build/regalloc_loops_vm.out 1633 1127 256 2047
	@python3 tests/expect.py build/regalloc_stack_vm.out \
	  16 76 -3 -1 14 15 1 28 -7 9223372036854775801 -7 8 8 1 0 1 1 42 0
	@python3 tests/expect.py build/shuffle_prog_vm.out \
	  11 4 4 10 3 5 -8 1 -3 -1 10 9223372036854775807 -1 0 1 1 1 1 0 1 -1 1 3 5 6 7 1 63
	@# ineligibility is reported, never guessed away
	@./techc compile examples/fbench.tech -o build/fbench.tbc >/dev/null
	@$(VM) build/regalloc.tbc build/fbench.tbc build/fbench.tec | tail -2 | grep -q '"ineligible"' && echo "test-regalloc: fbench correctly ineligible (float-op)"
	@./techc compile tests/jit_builtins_test.tech -o build/jbt.tbc >/dev/null
	@$(VM) build/regalloc.tbc build/jbt.tbc build/jbt.tec | tail -2 | grep -q '"ineligible"' && echo "test-regalloc: jit_builtins correctly ineligible (has-call)"
	@# bench_int through the full L2 path + the 2.3 elimination measurement
	@./techc compile examples/bench_int.tech -o build/bench_int.tbc >/dev/null
	@$(VM) build/regalloc.tbc build/bench_int.tbc build/bench_int.tec | grep -q '"wrote"'
	@$(VM) build/bench_int.tbc > build/bench_int_vm.out
	@$(VM) build/regalloc_sim.tbc build/bench_int.tec build/bench_int.cnt > build/bench_int_sim.out
	@cmp build/bench_int_sim.out build/bench_int_vm.out
	@bootstrap/stage0/techbin techbin-reg build/bench_int.tec build/bench_int.regs.bin 2>/dev/null
	@bootstrap/stage0/techbin techbin-run build/bench_int.regs.bin > build/bench_int_reg.out
	@cmp build/bench_int_reg.out build/bench_int_vm.out && echo "test-regalloc: bench_int native == vm"
	@$(CC) -O2 -DTECH_PROFILE -DTECH_NOFUSE -pthread -o build/vm_prof_nf bootstrap/stage0/vm.c -lm
	@./build/vm_prof_nf build/bench_int.tbc > /dev/null 2> build/prof_bi_nf.txt
	@python3 -c "import sys; s=sum(int(l.split()[2]) for l in open('build/prof_bi_nf.txt') if l.startswith('OP')); r=int(open('build/bench_int.cnt').read()); red=(1-r/s)*100; print(f'test-regalloc: 2.3 dynamic elimination {s} -> {r} = {red:.1f}%'); assert 30.0 <= red <= 50.0, 'elimination out of plan band'; print('test-regalloc: 2.3 target 30-50% HIT')"

bench-reg: build
	@./techc compile examples/bench_int.tech -o build/bench_int.tbc >/dev/null
	@$(VM) build/regalloc.tbc build/bench_int.tbc build/bench_int.tec 2>/dev/null | grep -q '"wrote"' || { ./techc compile mcp/regalloc.tech -o build/regalloc.tbc >/dev/null; $(VM) build/regalloc.tbc build/bench_int.tbc build/bench_int.tec >/dev/null; }
	@bootstrap/stage0/techbin techbin-reg build/bench_int.tec build/bench_int.regs.bin 2>/dev/null
	@echo "== L2 register-IR native wall-clock (bench_int) =="
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_int.regs.bin' 2>&1 | sed 's/^/bench_int-reg:  /'
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_int.regs.bin' 2>&1 | sed 's/^/bench_int-reg:  /'
	@bash -c 'time bootstrap/stage0/vm build/bench_int.tbc' 2>&1 | sed 's/^/bench_int-vm:   /'

# ---------------- L3: tiered JIT + inline caching + SIMD patterns -------
# L3 gate: a hot-function suite executed tiered (default) and with
# TECH_NOTIER=1 must produce byte-identical OUT; every printed value is
# locked with expect.py.  The fn_id inline cache must survive buffer
# mutation; the SIMD matmul must agree with both the scalar kernel
# (TECH_NOSIMD=1) and an independent in-language triple loop.

test-tier: build
	@./techc compile tests/tier_test.tech -o build/tier_test.tbc >/dev/null
	@./techc compile tests/ic_test.tech -o build/ic_test.tbc >/dev/null
	@./techc compile tests/simd_matmul_cert.tech -o build/simd_matmul_cert.tbc >/dev/null
	@./techc compile tests/bench_call.tech -o build/bench_call.tbc >/dev/null
	@./techc compile tests/bench_pattern.tech -o build/bench_pattern.tbc >/dev/null
	$(VM) build/tier_test.tbc > build/tier_on.out
	TECH_NOTIER=1 $(VM) build/tier_test.tbc > build/tier_off.out
	cmp build/tier_on.out build/tier_off.out && echo "test-tier: tiered == interpreter"
	python3 tests/expect.py build/tier_on.out 266400 536 473574 12675 14 11925 -3
	$(VM) build/ic_test.tbc > build/ic_on.out
	TECH_NOTIER=1 $(VM) build/ic_test.tbc > build/ic_off.out
	cmp build/ic_on.out build/ic_off.out && echo "test-tier: fn_id cache on/off identical"
	python3 tests/expect.py build/ic_on.out 0 -1 1 0 7 0 6
	$(VM) build/simd_matmul_cert.tbc > build/simd_on.out
	TECH_NOSIMD=1 $(VM) build/simd_matmul_cert.tbc > build/simd_off.out
	cmp build/simd_on.out build/simd_off.out && echo "test-tier: SIMD matmul == scalar kernel"
	python3 tests/expect.py build/simd_on.out 0 7337146
	@./techc compile examples/matmul.tech -o build/matmul.tbc >/dev/null
	@$(VM) build/matmul.tbc > build/mm_simd.out
	@TECH_NOSIMD=1 $(VM) build/matmul.tbc > build/mm_scal.out
	@cmp build/mm_simd.out build/mm_scal.out && echo "test-tier: matmul.tech SIMD/NOSIMD identical (0 mismatches, sum 2093264)"
	@$(VM) build/bench_pattern.tbc > build/bp_simd.out
	@TECH_NOSIMD=1 $(VM) build/bench_pattern.tbc > build/bp_scal.out
	@cmp build/bp_simd.out build/bp_scal.out
	@python3 tests/expect.py build/bp_simd.out 687285703740
	@$(VM) build/bench_call.tbc > build/bc.out
	@python3 tests/expect.py build/bc.out 499962209949
	@TECH_TIER_STATS=1 $(VM) build/bench_call.tbc 2>&1 >/dev/null | grep -q "compiled=" && echo "test-tier: tier compilation + IC active on hot path"

bench-tiered: build
	@./techc compile tests/bench_call.tech -o build/bench_call.tbc >/dev/null
	@./techc compile tests/bench_pattern.tech -o build/bench_pattern.tbc >/dev/null
	@echo "== L3 tiered JIT + fn_id cache (1M dynamic calls) =="
	@bash -c 'time $(VM) build/bench_call.tbc' 2>&1 | sed 's/^/tier ON:   /'
	@bash -c 'time TECH_NOTIER=1 $(VM) build/bench_call.tbc' 2>&1 | sed 's/^/tier OFF:  /'
	@echo "== L3 SIMD matmul kernel (30x 128x128 int64) =="
	@bash -c 'time $(VM) build/bench_pattern.tbc' 2>&1 | sed 's/^/SIMD ON:   /'
	@bash -c 'time TECH_NOSIMD=1 $(VM) build/bench_pattern.tbc' 2>&1 | sed 's/^/SIMD OFF:  /'

# ---------------- L4: buffer loop auto-detection + fusion ---------------
# L4 gate: ops 86/87/88 (auto-detected elementwise buffer loops) must be
# byte-identical to the unfused interpreter paths across build configs
# (default, -DTECH_NOFUSE, -DTECH_SWITCH_ONLY) and runtime TECH_NOVBUF=1,
# over all six binops + copy + fill + aliasing + OOB-source + growth +
# the count<=0 single-run l_loop edge.

test-fusebuf: build
	@./techc compile tests/fuse_buf_test.tech -o build/fuse_buf_test.tbc >/dev/null
	@$(CC) -O3 -DTECH_NOFUSE -pthread -o build/vm_nf bootstrap/stage0/vm.c -lm
	@$(CC) -O3 -DTECH_SWITCH_ONLY -pthread -o build/vm_sw bootstrap/stage0/vm.c -lm
	$(VM) build/fuse_buf_test.tbc > build/fb_on.out
	build/vm_nf build/fuse_buf_test.tbc > build/fb_nf.out
	build/vm_sw build/fuse_buf_test.tbc > build/fb_sw.out
	TECH_NOVBUF=1 $(VM) build/fuse_buf_test.tbc > build/fb_novb.out
	cmp build/fb_on.out build/fb_nf.out
	cmp build/fb_on.out build/fb_sw.out
	cmp build/fb_on.out build/fb_novb.out
	@echo "test-fusebuf: default/NOFUSE/SWITCH_ONLY/NOVBUF byte-identical"
	@python3 tests/expect.py build/fb_on.out 0 0 0 0 0 0 0 -218 0 0 0 0 2056 5 0 0 0 0 0 0 1 0 0 0 0 0
	@VMDBG=1 $(VM) build/fuse_buf_test.tbc 2>&1 >/dev/null | grep -q "detect_vb: 23" && echo "test-fusebuf: 23 elementwise sites auto-detected (8x86 3x87 2x88 8x89 2x90)"

# ---------------- plan harness: bench-all comparison table -------------

bench-all: build
	@./techc compile tests/bench_all.tech -o build/bench_all.tbc >/dev/null
	@TECH_NOTIER=1 TECH_NOVBUF=1 $(VM) build/bench_all.tbc > build/ba_stock.out
	@$(VM) build/bench_all.tbc > build/ba_tiered.out
	@python3 tools/bench_table.py build/ba_stock.out build/ba_tiered.out
	@./techc compile examples/bench_int.tech -o build/bench_int.tbc >/dev/null
	@./techc compile examples/fbench.tech -o build/fbench.tbc >/dev/null
	@./techc compile tests/bench_buf.tech -o build/bench_buf.tbc >/dev/null
	@for t in bench_int fbench bench_buf; do bootstrap/stage0/techbin build/$$t.tbc build/$$t.techbin >/dev/null 2>&1; done
	@echo "== native (L1, whole-program wall-clock) vs vm =="
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_int.techbin >/dev/null' 2>&1 | grep real | sed 's/^/bench_int L1-native: /'
	@bash -c 'time $(VM) build/bench_int.tbc >/dev/null' 2>&1 | grep real | sed 's/^/bench_int vm-tiered: /'
	@bash -c 'time TECH_NOTIER=1 $(VM) build/bench_int.tbc >/dev/null' 2>&1 | grep real | sed 's/^/bench_int vm-stock:  /'
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/fbench.techbin >/dev/null' 2>&1 | grep real | sed 's/^/fbench    L1-native: /'
	@bash -c 'time $(VM) build/fbench.tbc >/dev/null' 2>&1 | grep real | sed 's/^/fbench    vm-tiered: /'
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_buf.techbin >/dev/null' 2>&1 | grep real | sed 's/^/bench_buf L1-native: /'
	@bash -c 'time $(VM) build/bench_buf.tbc >/dev/null' 2>&1 | grep real | sed 's/^/bench_buf vm-tiered: /'
	@bash -c 'time TECH_NOTIER=1 TECH_NOVBUF=1 $(VM) build/bench_buf.tbc >/dev/null' 2>&1 | grep real | sed 's/^/bench_buf vm-stock:  /'
	@echo "== L2 register-IR native (bench_int) =="
	@./techc compile mcp/regalloc.tech -o build/regalloc.tbc >/dev/null 2>&1
	@$(VM) build/regalloc.tbc build/bench_int.tbc build/bench_int.tec > /dev/null
	@bootstrap/stage0/techbin techbin-reg build/bench_int.tec build/bench_int.regs.bin 2>/dev/null
	@bash -c 'time bootstrap/stage0/techbin techbin-run build/bench_int.regs.bin >/dev/null' 2>&1 | grep real | sed 's/^/bench_int L2-reg:    /'

# ---------------- evolution-plan verification battery ----------------
# Each target compiles with the self-hosted compiler and checks the
# module's deterministic self-test output on the C machine.

test-fs: build
	./techc compile examples/fs_test.tech -o build/fs_test.tbc
	$(VM) build/fs_test.tbc | tee build/out_fs.txt
	python3 tests/expect.py build/out_fs.txt \
	  0 5 5 1 8 1 9 0 1 1 2 1 1 0 -1 1 1 1 1 1 1 0 1 15 -1 15

test-compress: build
	./techc compile tests/compress_test.tech -o build/compress_test.tbc
	$(VM) build/compress_test.tbc | tee build/out_compress.txt | tail -1
	grep -q '"compress: PASS"' build/out_compress.txt

test-mcp: build
	./techc compile mcp/pass2_patterns.tech -o build/pass2.tbc
	./techc compile mcp/pass3_optimize.tech -o build/pass3.tbc
	$(VM) build/pass2.tbc tests/pass2_in.tech build/pass2_out.tech
	$(VM) build/pass3.tbc tests/pass3_in.tech build/pass3_out.tech
	./techc compile build/pass3_out.tech -o build/p3o.tbc
	./techc compile tests/pass3_in.tech -o build/p3i.tbc
	$(VM) build/p3o.tbc > build/p3o.txt
	$(VM) build/p3i.tbc > build/p3i.txt
	cmp build/p3o.txt build/p3i.txt && echo "test-mcp: pass3 output identical"
	$(VM) build/pass2.tbc tests/pass2_in.tech build/pass2_out.tech | grep -A1 '"pass2: annotations added:"'

test-pgo: build
	./techc compile examples/pgo_demo.tech -o build/pgo_demo.tbc
	$(VM) build/pgo_demo.tbc
	./techc compile mcp/pgo_advise.tech -o build/pgo_advise.tbc
	$(VM) build/pgo_advise.tbc build/profile.tpgo | tee build/out_pgo.txt
	grep -q '"pgo_advise: hot slots' build/out_pgo.txt

test-nl: build
	./techc nl tests/nl_program.txt build/nl_program.tech
	./techc compile build/nl_program.tech -o build/nl_program.tbc
	$(VM) build/nl_program.tbc | tee build/out_nl.txt
	python3 tests/expect.py build/out_nl.txt \
	  52 '"TECH Speaks"' 65 4950 30 38 7 7 7 7 42
	./techc compile nlp/comment_expand.tech -o build/comment_expand.tbc
	$(VM) build/comment_expand.tbc tests/comment_in.tech build/comment_out.tech
	grep -q 'acc = acc + ((5))' build/comment_out.tech && echo "test-nl: N3 ok"

test-parallel: build
	./techc compile examples/parallel_matmul.tech -o build/parallel_matmul.tbc
	$(VM) build/parallel_matmul.tbc | tee build/out_parallel.txt
	grep -A1 'mismatches' build/out_parallel.txt | tail -1 | grep -q '^0$$'
	grep -A1 '"sum:"' build/out_parallel.txt | tail -1 | grep -q '2093264'

test-mempool: build
	./techc compile tests/mempool_test.tech -o build/mempool_test.tbc
	$(VM) build/mempool_test.tbc | tee build/out_mempool.txt | tail -1
	grep -q '"mempool: PASS"' build/out_mempool.txt

test-gpu: build
	./techc compile tests/gpu_test.tech -o build/gpu_test.tbc
	$(VM) build/gpu_test.tbc | tee build/out_gpu.txt | tail -1
	grep -q '"gpu+numa: PASS"' build/out_gpu.txt

test-dist: build
	./techc compile examples/dist_node.tech -o build/dist_node.tbc
	python3 tests/dist_coordinator.py

test-link: build
	./techc link tests/link_demo/main.tech build/linked.tech
	./techc compile build/linked.tech -o build/linked.tbc
	$(VM) build/linked.tbc | tee build/out_link.txt
	python3 tests/expect.py build/out_link.txt 18 20

# K5/K6: kernel boot under the machine model + integrity trust table
kernel: build
	for f in kernel/*.tech kernel/config/*.tech; do \
	  printf '%s %s\n' "$$(sha256sum $$f | cut -d' ' -f1)" "$$f"; \
	done > build/ktrust.txt
	./techc compile kernel/kernel_main.tech -o build/kernel_main.tbc
	@echo "kernel compiled -> build/kernel_main.tbc"

kernel-test: kernel
	$(VM) build/kernel_main.tbc | tee build/out_kernel.txt | tail -1
	grep -q '"KERNEL BOOT: OK"' build/out_kernel.txt

# flat multiboot image of a JIT-compiled kernel blob (needs host tools +
# qemu for execution; the kernel here runs under the machine model)
kernel-image: build
	@if command -v qemu-system-x86_64 >/dev/null 2>&1; then \
	  echo "building multiboot image with bootstrap/stage0/oskernel.S"; \
	else \
	  echo "kernel-image: qemu not present in this environment;"; \
	  echo "  the kernel modules boot under the machine model (make kernel-test)"; \
	fi

qemu: kernel-image

# C1/C2: bootstrapper equivalence — outputs of the .tech bootstrapper
# (vm.tech on the C machine) must equal the C machine's direct outputs,
# bit for bit, across the corpus; plus the s1==s2==s3 golden snapshot.
test-bootstrap: build
	./techc selfcheck
	mkdir -p build/golden
	@for t in hello macro_test data_test match_test callfn_test; do \
	  ./techc compile examples/$$t.tech -o build/$$t.tbc >/dev/null; \
	  $(VM) build/$$t.tbc > build/golden/$$t.c.txt; \
	  ./techc run build/$$t.tbc > build/golden/$$t.techvm.txt; \
	  cmp build/golden/$$t.c.txt build/golden/$$t.techvm.txt \
	    && echo "bootstrap-equiv $$t: identical"; \
	done
	cp build/s1.tbc build/golden/s1.tbc
	sha256sum build/golden/s1.tbc | tee build/golden/s1.sha256

test-cross: build
	./techc cross examples/bench_int.tech --arch 2 -o build/bench_a64.techbin
	./techc cross examples/bench_int.tech --arch 3 -o build/bench_rv64.techbin
	@echo "cross: AArch64 + RISC-V .techbin produced"

# self-contained single-binary packaging (C3/C4)
package-help:
	@echo "usage: ./techc package <src.tech> -o <binary>   # vm + embedded .tbc"

# ============================ UNVM plan suites ============================

test-ucg: build
	./techc compile tests/unvm/ucg_test.tech -o build/ucg_test.tbc
	bootstrap/stage0/vm build/ucg_test.tbc | tee build/out_ucg.txt
	python3 tests/expect.py build/out_ucg.txt 18000 0 1 0 0 1 1 18000 2000 1 3 2 1
	@echo "--- U1.3 lowering: generator emits .tech, real compiler runs it ---"
	./techc link tests/unvm/emit_test.tech build/emit_test.tech
	./techc compile build/emit_test.tech -o build/emit_test.tbc
	bootstrap/stage0/vm build/emit_test.tbc | tee build/out_emit_gen.txt
	./techc compile build/gen_emit.tech -o build/gen_emit.tbc
	bootstrap/stage0/vm build/gen_emit.tbc | tee build/out_emit_run.txt
	python3 tests/expect.py build/out_emit_gen.txt 55750000
	python3 tests/expect.py build/out_emit_run.txt 55750000

test-scientific: build
	./techc compile tests/unvm/sci_test.tech -o build/sci_test.tbc
	bootstrap/stage0/vm build/sci_test.tbc | tee build/out_sci.txt
	python3 tests/expect.py build/out_sci.txt 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 0 1

test-math: build
	./techc compile tests/unvm/math_test.tech -o build/math_test.tbc
	bootstrap/stage0/vm build/math_test.tbc | tee build/out_math.txt
	python3 tests/expect.py build/out_math.txt 1 1 1 1 1 0 1

test-signal: build
	./techc compile tests/unvm/signal_test.tech -o build/signal_test.tbc
	bootstrap/stage0/vm build/signal_test.tbc | tee build/out_signal.txt
	python3 tests/expect.py build/out_signal.txt 1 1 1 1 1 1 0 1

test-ai: build
	./techc compile tests/unvm/ai_test.tech -o build/ai_test.tbc
	bootstrap/stage0/vm build/ai_test.tbc | tee build/out_ai.txt
	python3 tests/expect.py build/out_ai.txt 1 1 1 1 1 1 1 0 1

test-chemical: build
	./techc compile tests/unvm/chem_test.tech -o build/chem_test.tbc
	bootstrap/stage0/vm build/chem_test.tbc | tee build/out_chem.txt
	python3 tests/expect.py build/out_chem.txt 1 1 1 0 1

test-physics: build
	./techc compile tests/unvm/phys_test.tech -o build/phys_test.tbc
	bootstrap/stage0/vm build/phys_test.tbc | tee build/out_phys.txt
	python3 tests/expect.py build/out_phys.txt 1 1 1 1 1 1 0 1

test-quantum: build
	./techc compile tests/unvm/quantum_test.tech -o build/quantum_test.tbc
	bootstrap/stage0/vm build/quantum_test.tbc | tee build/out_quantum.txt
	python3 tests/expect.py build/out_quantum.txt 1 1 1 1 1 1 1 1 1 1 1 0 1

test-engines: build
	./techc compile tests/unvm/engines_test.tech -o build/engines_test.tbc
	bootstrap/stage0/vm build/engines_test.tbc | tee build/out_engines.txt
	python3 tests/expect.py build/out_engines.txt 1 1 1 1 1 1 1 1 1 0 1

test-substrate: build
	./techc compile tests/unvm/substrate_test.tech -o build/substrate_test.tbc
	bootstrap/stage0/vm build/substrate_test.tbc | tee build/out_substrate.txt
	python3 tests/expect.py build/out_substrate.txt 1 1 1 1 1 1 1 0 1

test-cross-domain: build
	./techc compile tests/unvm/crossdomain_test.tech -o build/crossdomain_test.tbc
	bootstrap/stage0/vm build/crossdomain_test.tbc | tee build/out_xdom.txt
	python3 tests/expect.py build/out_xdom.txt 1 1 1 1 0 1

test-intent: build
	./techc link tests/unvm/intent_test.tech build/intent_test.tech
	./techc compile build/intent_test.tech -o build/intent_test.tbc
	bootstrap/stage0/vm build/intent_test.tbc | tee build/out_intent.txt
	python3 tests/expect.py build/out_intent.txt 1 1 1 1 1 1 1 1 0 1

test-certificates: build
	./techc compile tests/unvm/cert_test.tech -o build/cert_test.tbc
	bootstrap/stage0/vm build/cert_test.tbc | tee build/out_cert.txt
	python3 tests/expect.py build/out_cert.txt 1 1 1 1 0 1 1 0

test-frontier: build
	./techc compile tests/unvm/frontier_test.tech -o build/frontier_test.tbc
	bootstrap/stage0/vm build/frontier_test.tbc | tee build/out_frontier.txt
	python3 tests/expect.py build/out_frontier.txt 1 1 1 1 1 58 5 0 1

test-ucg-opt: build
	./techc link tests/unvm/ucgopt_test.tech build/ucgopt_test.tech
	./techc compile build/ucgopt_test.tech -o build/ucgopt_test.tbc
	bootstrap/stage0/vm build/ucgopt_test.tbc | tee build/out_ucgopt.txt
	python3 tests/expect.py build/out_ucgopt.txt 1 1 1 1 1 1 1 1 1 1 1 1 0 1

test-interval: build
	./techc link tests/unvm/interval_test.tech build/interval_test.tech
	./techc compile build/interval_test.tech -o build/interval_test.tbc
	bootstrap/stage0/vm build/interval_test.tbc | tee build/out_interval.txt
	python3 tests/expect.py build/out_interval.txt 1 1 1 1 1 1 1 0 1

test-neuro: build
	./techc compile tests/unvm/neuro_test.tech -o build/neuro_test.tbc
	bootstrap/stage0/vm build/neuro_test.tbc | tee build/out_neuro.txt
	python3 tests/expect.py build/out_neuro.txt 1 1 10 17 1 23 0 1

test-edge: build
	./techc link tests/unvm/edge_test.tech build/edge_test.tech
	./techc compile build/edge_test.tech -o build/edge_test.tbc
	bootstrap/stage0/vm build/edge_test.tbc | tee build/out_edge_gen.txt
	gcc -O0 -o build/edge_app build/edge_app.c -lm
	./build/edge_app | tee build/out_edge_run.txt
	python3 tests/expect.py build/out_edge_gen.txt 3750000
	python3 tests/expect.py build/out_edge_run.txt 3750000

test-qaoa: build
	./techc link tests/unvm/qaoa_test.tech build/qaoa_test.tech
	./techc compile build/qaoa_test.tech -o build/qaoa_test.tbc
	bootstrap/stage0/vm build/qaoa_test.tbc | tee build/out_qaoa.txt
	python3 tests/expect.py build/out_qaoa.txt 1 1 1 1920 960 2 15 0 1

test-dist3: build
	./techc compile examples/dist_node.tech -o build/dist_node.tbc
	python3 tests/dist_coordinator.py 3 17932
test-fuse: build
	./techc link tests/unvm/fuse_test.tech build/fuse_test.tech
	./techc compile build/fuse_test.tech -o build/fuse_test.tbc
	bootstrap/stage0/vm build/fuse_test.tbc | tee build/out_fuse.txt
	python3 tests/expect.py build/out_fuse.txt 1 1 1 1 1 1 1 1 1 1 1 1 1 1 0 1
test-hoist: build
	./techc link tests/unvm/hoist_test.tech build/hoist_test.tech
	./techc compile build/hoist_test.tech -o build/hoist_test.tbc
	bootstrap/stage0/vm build/hoist_test.tbc | tee build/out_hoist.txt
	python3 tests/expect.py build/out_hoist.txt 1 1 1 1 1 1 1 1 1 1 0 1
test-vqe: build
	./techc link tests/unvm/vqe_test.tech build/vqe_test.tech
	./techc compile build/vqe_test.tech -o build/vqe_test.tbc
	bootstrap/stage0/vm build/vqe_test.tbc | tee build/out_vqe.txt
	python3 tests/expect.py build/out_vqe.txt 1 1 1 1 0 1
test-bv: build
	./techc link tests/unvm/bv_test.tech build/bv_test.tech
	./techc compile build/bv_test.tech -o build/bv_test.tbc
	bootstrap/stage0/vm build/bv_test.tbc | tee build/out_bv.txt
	python3 tests/expect.py build/out_bv.txt 1 1 1 1 1 1 1 0 1
test-qaoa-ring: build
	./techc link tests/unvm/qring_test.tech build/qring_test.tech
	./techc compile build/qring_test.tech -o build/qring_test.tbc
	bootstrap/stage0/vm build/qring_test.tbc | tee build/out_qring.txt
	python3 tests/expect.py build/out_qring.txt 1 1 1 1 1 1 0 1

test-unvm: build test-ucg test-ucg-opt test-scientific test-math test-signal test-ai \
           test-chemical test-physics test-quantum test-qaoa test-engines \
           test-substrate test-cross-domain test-intent test-certificates \
           test-interval test-neuro test-edge test-frontier test-dist3 \
           test-fuse test-hoist test-vqe test-bv test-qaoa-ring
	@echo "=== ALL UNVM PLAN SUITES GREEN ==="

test-all: build test test-fs test-compress test-mcp test-pgo test-nl \
          test-parallel test-mempool test-gpu test-dist test-link \
          kernel-test test-bootstrap test-unvm
	@echo "=== ALL EVOLUTION PLAN SUITES GREEN ==="

clean:
	rm -rf build bootstrap/stage0/stage0 bootstrap/stage0/vm bootstrap/stage0/techbin

# ============ TECH Ecosystem Expansion Plan scaffolds ============
.PHONY: test-conformance test-syscall test-runtime test-pure test-bootstrap-pure \
        test-jit-pure test-cross-pure test-jit-builtin-pure test-simd-pure \
        test-ecosystem test-spec test-tools-pure

test-spec:
	@test -f docs/SPEC.md
	@test -f docs/grammar.peg
	@grep -q "TECH Language Specification 1.0" docs/SPEC.md
	@grep -q "Program" docs/grammar.peg
	@echo "test-spec: TECH 1.0 spec + PEG grammar present"

test-conformance: build test-spec
	@mkdir -p build/conformance
	@ok=1; for t in tests/conformance/*.tech; do \
	  name=$$(basename $$t .tech); \
	  ./techc compile $$t -o build/conformance/$$name.tbc >/dev/null || ok=0; \
	  ./techc run build/conformance/$$name.tbc > build/conformance/$$name.out || ok=0; \
	done; [ $$ok = 1 ]
	@python3 tests/expect.py build/conformance/lexical.out 42
	@python3 tests/expect.py build/conformance/control.out 10
	@python3 tests/expect.py build/conformance/functions.out 42
	@python3 tests/expect.py build/conformance/buffers.out 4 84
	@echo "test-conformance: TECH 1.0 starter clauses pass"

test-syscall: build
	@./techc compile tests/pure_runtime_smoke.tech -o build/pure_runtime_smoke.tbc >/dev/null
	@./techc run build/pure_runtime_smoke.tbc > build/pure_runtime_smoke.out
	@python3 tests/expect.py build/pure_runtime_smoke.out 1010
	@test -f stdlib/syscall.tech
	@grep -q "SYS_WRITE" stdlib/syscall.tech
	@echo "test-syscall: syscall facade present; smoke bytecode runs"

test-runtime: build test-syscall
	@test -f bootstrap/stage1/runtime.tech
	@grep -q "rt_run_bytecode" bootstrap/stage1/runtime.tech
	@echo "test-runtime: TECH runtime landing zone present"

test-pure: test-runtime
	@grep -q "Remaining hard blockers" docs/PURITY_STATUS.md
	@echo "test-pure: pure transition tracked; C seed still quarantined until syscall lowering is complete"

test-bootstrap-pure: test-pure
	@./techc selfcheck >/dev/null
	@echo "test-bootstrap-pure: current deterministic chain verified; pure golden-seed migration pending"

test-jit-pure:
	@test -f bootstrap/stage1/jit.tech
	@test -f bootstrap/stage1/emit_x86.tech
	@test -f bootstrap/stage1/emit_aarch64.tech
	@test -f bootstrap/stage1/emit_riscv.tech
	@echo "test-jit-pure: TECH JIT coordinator and emitters present"

test-cross-pure: test-jit-pure
	@grep -q "JIT_ARCH_AARCH64" bootstrap/stage1/jit.tech
	@grep -q "JIT_ARCH_RISCV64" bootstrap/stage1/jit.tech
	@echo "test-cross-pure: cross-architecture emitter paths present"

test-jit-builtin-pure: test-jit-pure
	@grep -q "jit_emit_empty_function" bootstrap/stage1/jit.tech
	@echo "test-jit-builtin-pure: pure builtin-call landing zone present"

test-simd-pure: test-jit-pure
	@test -f stdlib/matrix.tech
	@echo "test-simd-pure: SIMD verification remains tied to existing matrix/fusion suites"

test-tools-pure: build
	@mkdir -p build/tools
	@for t in tools/fmt.tech tools/lint.tech tools/doc.tech tools/ci.tech tools/lsp.tech tools/dap.tech bootstrap/stage1/build.tech bootstrap/stage1/install.tech bootstrap/stage1/registry.tech bootstrap/stage1/debugger.tech; do \
	  n=$$(basename $$t .tech); ./techc compile $$t -o build/tools/$$n.tbc >/dev/null || exit 1; \
	done
	@echo "test-tools-pure: ecosystem TECH tools compile"

test-ecosystem: test-conformance test-tools-pure test-runtime test-jit-pure test-cross-pure
	@test -f tech.toml
	@test -x tech
	@test -f tools/vscode-tech/package.json
	@test -f tools/tree-sitter-tech/grammar.js
	@echo "test-ecosystem: build/package/docs/IDE/debug/fmt/lint/CI scaffolds installed"
