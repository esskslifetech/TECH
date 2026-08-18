# TECH project Makefile — everything in .tech, on the C machine.
#
# Author: K-S (Kanishk-Soni)
# Company: ESS-KS Life Tech
# Repository: https://github.com/esskslifetech/TECH
#
#   stage0/compiler.c   the C seed: compiles the .tech compiler
#   stage0/vm.c         the C machine: interprets .tbc (the "CPU")
#   stage1/compiler.tech  the compiler, written in TECH
#   stage1/vm.tech        the VM, written in TECH

CC ?= cc

.PHONY: all build test demo clean bootstrap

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

clean:
	rm -rf build bootstrap/stage0/stage0 bootstrap/stage0/vm bootstrap/stage0/techbin
