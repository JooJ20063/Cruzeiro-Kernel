/* SPDX-License-Identifier: Apache-2.0 */
#include <kernel/version.h>
#include <libk/memory.h>
#include <stdint.h>

#define UART0 ((volatile uint8_t *)0x10000000UL)
#define UART_LSR 5
#define UART_TX_READY 0x20U
#define VIRT_RAM_END 0x88000000UL
#define SBI_EXT_SRST 0x53525354UL

_Static_assert(sizeof(uintptr_t) == 8, "RV64 requires 64-bit addresses");
_Static_assert(sizeof(size_t) == sizeof(void *), "invalid size_t");
extern char __stack_top[];
extern int rv_probe_trap(void);
volatile uintptr_t rv_bss_witness;

static void put_byte(char c) {
    while ((UART0[UART_LSR] & UART_TX_READY) == 0U) { }
    UART0[0] = (uint8_t)c;
}

static void print(const char *s) {
    while (*s) {
        if (*s == '\n') put_byte('\r');
        put_byte(*s++);
    }
}

static void hex(uintptr_t n) {
    print("0x");
    for (int i = 60; i >= 0; i -= 4)
        put_byte("0123456789ABCDEF"[(n >> i) & 15U]);
}

/* SBI SRST: shutdown. A return from firmware is itself a boot failure. */
static _Noreturn void shutdown(unsigned long reason) {
    register unsigned long a0 __asm__("a0") = 0;
    register unsigned long a1 __asm__("a1") = reason;
    register unsigned long a6 __asm__("a6") = 0;
    register unsigned long a7 __asm__("a7") = SBI_EXT_SRST;
    __asm__ volatile ("ecall" : "+r"(a0), "+r"(a1) : "r"(a6), "r"(a7) : "memory");
    print("RV0: SBI shutdown failed\n");
    for (;;) __asm__ volatile ("wfi");
}

static _Noreturn void fail(const char *reason) {
    print("RV0: FAIL ");
    print(reason);
    print("\n");
    shutdown(1);
}

/* RV0 checks only the FDT envelope on the fixed 128 MiB virt machine.
 * Do not use the blob for allocation until the memory map is parsed. */
static int dtb_header_ok(uintptr_t addr) {
    static const uint8_t magic[] = {0xd0, 0x0d, 0xfe, 0xed};
    if ((addr & 7U) || addr < (uintptr_t)__stack_top || addr > VIRT_RAM_END - 40U)
        return 0;
    const uint8_t *p = (const uint8_t *)addr;
    if (memcmp(p, magic, sizeof(magic)) != 0)
        return 0;
    uint32_t size = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) |
                    ((uint32_t)p[6] << 8) | p[7];
    return size >= 40U && size <= VIRT_RAM_END - addr;
}

_Noreturn void rv_boot(uintptr_t hart, uintptr_t dtb, uintptr_t initial_sp) {
    print("\n[INF] " CZK_NAME " " CZK_VERSION " (" CZK_SHORT_NAME "_" CZK_ARCH ")\n");
    print("[INF] hart=");
    hex(hart);
    print(" dtb=");
    hex(dtb);
    print(" sp=");
    hex(initial_sp);
    print("\n");

    if (initial_sp != (uintptr_t)__stack_top || (initial_sp & 15U)) fail("STACK");
    if (rv_bss_witness != 0U) fail("BSS");
    if (!dtb_header_ok(dtb)) fail("DTB");
    char buf[8];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "CZK", 3);
    memmove(buf + 1, buf, 3);
    if (memcmp(buf, "CCZK\0\0\0", sizeof(buf)) != 0) fail("LIBK");
    if (!rv_probe_trap()) fail("TRAP");
    print("RV0: STACK BSS DTB LIBK TRAP OK\n");
    shutdown(0);
}
