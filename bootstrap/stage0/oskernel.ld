/* oskernel.ld — TECH OS kernel: flat multiboot raw image loaded at 1 MiB.
   IMAGE_END feeds the AOUT-kludge load_end_addr in the multiboot header. */
OUTPUT_FORMAT(binary)
ENTRY(_start)
SECTIONS {
    . = 0x100000;
    .multiboot : { *(.multiboot) }
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) }
    .blob : { *(.blob) }
    IMAGE_END = .;
}
