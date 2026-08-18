/* runblob.c — cross-arch .techbin runner (D4).
 *
 * This is the counterpart of "techbin-run" in jit.c, but written to be
 * compiled for any target with a C ABI (aarch64-linux-gnu-gcc,
 * riscv64-linux-gnu-gcc) and executed under qemu-user for verification.
 *
 * The .techbin native section holds a single function with the C ABI
 *   void f(int64_t *stack, int64_t *out, int64_t *outn,
 *          int64_t *glob, uint8_t *flags)
 * so we can cast the blob to that type and call it directly.
 *
 * This is NOT part of the self-hosting toolchain's language surface
 * (everything in .tech); it is the JIT's execution harness, the same
 * category as bootstrap/stage0/jit.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

typedef void (*jitfn)(int64_t *stack, int64_t *out, int64_t *outn,
                      int64_t *glob, uint8_t *flags);

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: runblob <file.techbin>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "runblob: cannot open %s\n", argv[1]); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *whole = malloc((size_t)n);
    if (fread(whole, 1, (size_t)n, f) != (size_t)n) return 1;
    fclose(f);
    if (memcmp(whole, "TECHBIN\0", 8)) { fprintf(stderr, "runblob: bad header\n"); return 1; }
    /* header layout: "TECHBIN\0"(8) + 8 reserved + version u16 @16 + arch u16 @18
       + flags u32 + section count u16 @24; section table starts at byte 32 */
    unsigned arch = whole[18] | (whole[19] << 8);
#if defined(__aarch64__)
    if (arch != 2) { fprintf(stderr, "runblob: this binary runs arch 2 (AArch64), file is arch %u\n", arch); return 1; }
#elif defined(__riscv) && (__riscv_xlen == 64)
    if (arch != 3) { fprintf(stderr, "runblob: this binary runs arch 3 (RISC-V64), file is arch %u\n", arch); return 1; }
#else
    if (arch != 1) { fprintf(stderr, "runblob: host arch mismatch\n"); return 1; }
#endif
    size_t p = 32;
    uint64_t meta_n = 0; for (int i = 0; i < 8; i++) meta_n |= ((uint64_t)whole[p+i]) << (8*i); p += 8; p += meta_n;
    uint64_t tbc_n = 0;  for (int i = 0; i < 8; i++) tbc_n  |= ((uint64_t)whole[p+i]) << (8*i); p += 8; p += tbc_n;
    uint64_t nat_n = 0;  for (int i = 0; i < 8; i++) nat_n  |= ((uint64_t)whole[p+i]) << (8*i); p += 8;
    uint8_t *nat = whole + p;
    int64_t ng; if (nat_n < 8) { fprintf(stderr, "runblob: empty native section\n"); return 1; }
    memcpy(&ng, nat, 8);
    size_t code_len = nat_n - 8;
    void *mem = mmap(NULL, code_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { fprintf(stderr, "runblob: mmap failed\n"); return 1; }
    memcpy(mem, nat + 8, code_len);
    if (mprotect(mem, code_len, PROT_READ | PROT_EXEC)) { perror("mprotect"); return 1; }
    int64_t *stack = calloc((size_t)1 << 20, 8);
    int64_t *out = calloc(4096, 8);
    uint8_t *flags = calloc(4096, 1);
    int64_t outn = 0;
    int64_t *glob = calloc((size_t)(ng > 0 ? ng : 1), 8);
    jitfn fn = (jitfn)mem;
    fn(stack, out, &outn, glob, flags);
    for (int64_t i = 0; i < outn; i++) {
        if (flags[i]) printf("%.6g\n", (double)*(double*)(&out[i]));
        else printf("%lld\n", (long long)out[i]);
    }
    munmap(mem, code_len);
    return 0;
}
