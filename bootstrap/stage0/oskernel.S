/* oskernel.S — TECH OS bootstrap (flat multiboot raw image, x86-64 long mode).
 *
 * The linker produces a single flat binary (OUTPUT_FORMAT(binary)) loaded
 * by QEMU at 1 MiB via the multiboot AOUT-kludge header:
 *   - multiboot header with load_addr/entry_addr (entry = 1 MiB + 0x10)
 *   - 32-bit entry: GDT, identity page tables (2 MiB pages over 4 GiB),
 *     PAE + EFER.LME + paging, far jump to 64-bit
 *   - 64-bit code: reload segments, set stack, call kernel_main (oskernel.c)
 *   - the JIT-compiled .tech kernel blob (.incbin)
 *
 * Non-.tech bootstrap component (the "machine").
 */

.set MB_MAGIC, 0x1BADB002
.set MB_FLAGS, 0x10003          /* align modules + memory map + AOUT kludge */

.section .multiboot, "a"
.align 4
.long MB_MAGIC
.long MB_FLAGS
.long -(MB_MAGIC + MB_FLAGS)
.long 0x100000                  /* header_addr */
.long 0x100000                  /* load_addr */
.long IMAGE_END                 /* load_end_addr  (linker symbol) */
.long IMAGE_END                 /* bss_end_addr */
.long 0x100010                  /* entry_addr     (skip the header) */

.section .data
.align 4096
pml4: .skip 4096
pdpt: .skip 4096
pd0:  .skip 4096
pd1:  .skip 4096
pd2:  .skip 4096
pd3:  .skip 4096
.align 16
gdt:
    .quad 0x0000000000000000   /* null */
    .quad 0x00CF9A000000FFFF   /* 32-bit code  (0x08) */
    .quad 0x00CF92000000FFFF   /* data          (0x10) */
    .quad 0x00AF9A000000FFFF   /* 64-bit code   (0x18) */
    .quad 0x00AF92000000FFFF   /* 64-bit data   (0x20) */
gdt_end:
.align 8
gdtr:
    .short gdt_end - gdt - 1
    .long gdt

.section .text
.code32
.global _start
_start:
    cli
    lgdt gdtr

    /* clear pml4 + pdpt + 4 PDs (3072 qwords) */
    lea  pml4, %edi
    xor  %eax, %eax
    mov  $3072, %ecx
    rep  stosl

    /* pml4[0] = pdpt | 3 */
    lea  pdpt, %eax
    orl  $3, %eax
    mov  %eax, pml4

    /* pdpt[0..3] = pdN | 3 */
    lea  pd0, %eax
    orl  $3, %eax
    mov  %eax, pdpt
    addl $4096, %eax
    mov  %eax, pdpt + 8
    addl $4096, %eax
    mov  %eax, pdpt + 16
    addl $4096, %eax
    mov  %eax, pdpt + 24

    /* fill PDs: pd[d][i] = (base + i*2MiB) | 0x83 (PS|RW|P) */
    lea  pd0, %edi
    xor  %ebx, %ebx
    mov  $4, %ecx
1:  push %ecx
    mov  $512, %ecx
    mov  %ebx, %eax
    orl  $0x83, %eax
2:  mov  %eax, (%edi)
    addl $8, %edi
    addl $0x200000, %eax
    decl %ecx
    jnz  2b
    pop  %ecx
    decl %ecx
    jnz  1b

    /* PAE */
    mov  %cr4, %eax
    orl  $0x20, %eax
    mov  %eax, %cr4
    /* cr3 = pml4 */
    lea  pml4, %eax
    mov  %eax, %cr3
    /* EFER.LME */
    mov  $0xC0000080, %ecx
    rdmsr
    orl  $0x100, %eax
    wrmsr
    /* paging on */
    mov  %cr0, %eax
    orl  $0x80000000, %eax
    mov  %eax, %cr0

    /* far jump to 64-bit code */
    ljmp $0x18, $longmode

.code64
longmode:
    mov  $0x10, %ax
    mov  %ax, %ds
    mov  %ax, %es
    mov  %ax, %ss
    mov  %ax, %fs
    mov  %ax, %gs
    lea  kstack_end(%rip), %rsp
    call kernel_main
1:  hlt
    jmp  1b

.section .bss
.align 16
kstack: .skip 65536
kstack_end:

/* the JIT-compiled .tech kernel (glob-count u64 + x86-64 code) */
.section .blob, "a"
.global blob_start
.global blob_end
blob_start:
    .incbin "os_kernel.native"
blob_end:
