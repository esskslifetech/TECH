/* oskernel.c — TECH OS kernel stub (the "machine" side of S5).
 *
 * kernel_main runs after the long-mode bootstrap (oskernel.S). It
 * initializes the COM1 serial port, then invokes the JIT-compiled .tech
 * kernel blob embedded in the image (added by objcopy -I binary):
 *
 *   void f(int64_t *stack, int64_t *out, int64_t *outn,
 *          int64_t *glob, uint8_t *flags)
 *
 * which is exactly the techbin runner signature. The blob's OUT stream
 * (YIELD) is printed to serial afterwards. The .tech kernel exits QEMU
 * via the isa-debug-exit device (port 0x501, code (v<<1)|1) — so the
 * verification harness gets both the serial log and the exit code.
 *
 * Non-.tech bootstrap component (same category as vm.c / jit.c).
 */

#include <stdint.h>

typedef int64_t i64;
typedef uint64_t u64;
typedef uint8_t u8;

extern const u8 blob_start[];
extern const u8 blob_end[];

/* static buffers: the blob's operand stack is 2^16 entries (512 KiB),
   too large for the 64 KiB kernel stack */
static i64 operand_stack[1 << 16];
static i64 out_buf[4096];
static u8  flags_buf[4096];
static i64 glob_buf[4096];

#define COM1 0x3F8u

static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }

static void serial_init(void) {
    outb(COM1 + 1, 0);      /* IER: no interrupts */
    outb(COM1 + 3, 0x80);   /* LCR: DLAB on */
    outb(COM1 + 0, 1);      /* DLL: 115200 */
    outb(COM1 + 1, 0);      /* DLM */
    outb(COM1 + 3, 0x03);   /* LCR: 8N1 */
    outb(COM1 + 2, 0xC7);   /* FCR: FIFO */
    outb(COM1 + 4, 0x0B);   /* MCR: DTR+RTS */
}
static void s_putc(char c) { while (!(inb(COM1 + 5) & 0x20)) {} outb(COM1, (uint8_t)c); }
static void s_puts(const char *s) { while (*s) s_putc(*s++); }
static void s_i64(i64 v) {
    if (v < 0) { s_putc('-'); }
    u64 u = v < 0 ? (u64)(-(v + 1)) + 1 : (u64)v;
    char b[24]; int n = 0;
    do { b[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
    while (n) s_putc(b[--n]);
}

typedef void (*blobfn)(i64 *, i64 *, i64 *, i64 *, u8 *);

void kernel_main(void) {
    serial_init();
    s_puts("TECHOS: boot OK, entering .tech kernel\r\n");

    u64 ng = *(const u64 *)blob_start;
    if (ng > 4096) ng = 4096;
    for (u64 i = 0; i < ng; i++) glob_buf[i] = 0;

    blobfn fn = (blobfn)(blob_start + 8);
    i64 outn = 0;
    fn(operand_stack, out_buf, &outn, glob_buf, flags_buf);

    s_puts("TECHOS: kernel returned; out stream:\r\n");
    for (i64 i = 0; i < outn; i++) { s_i64(out_buf[i]); s_puts("\r\n"); }

    /* the last OUT value is the exit status: print it, then write the
       isa-debug-exit port so QEMU terminates with (code<<1)|1 */
    int exitcode = outn > 0 ? (int)(out_buf[outn - 1] & 0xFF) : 0;
    s_puts("TECHOS: exit code: ");
    s_i64(exitcode);
    s_puts("\r\n");
    outb(0x501, (uint8_t)exitcode);

    for (;;) __asm__ volatile("hlt");
}
