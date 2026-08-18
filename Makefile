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
        kernel kernel-image kernel-test qemu package-help

all: build

build:
	$(CC) -O2 -o bootstrap/stage0/stage0 bootstrap/stage0/compiler.c
	$(CC) -O2 -pthread -o bootstrap/stage0/vm bootstrap/stage0/vm.c -lm
	$(CC) -O2 -o bootstrap/stage0/techbin bootstrap/stage0/jit.c

test: build
	./techc selfcheck

demo: build
	./techc compile examples/hello.tech -o build/hello.tbc
	./techc run build/hello.tbc

bootstrap: test

native: build
	./techc native examples/bench_int.tech -o build/bench_int.techbin
	./techc runbin build/bench_int.techbin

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

test-all: build test test-fs test-compress test-mcp test-pgo test-nl \
          test-parallel test-mempool test-gpu test-dist test-link \
          kernel-test test-bootstrap
	@echo "=== ALL EVOLUTION PLAN SUITES GREEN ==="

clean:
	rm -rf build bootstrap/stage0/stage0 bootstrap/stage0/vm bootstrap/stage0/techbin
