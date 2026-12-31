/* SPDX-License-Identifier: Apache-2.0 */
#include <kernel/version.h>
#include <libk/memory.h>
#include <stdint.h>
#include "memory.h"

#define UART0 ((volatile uint8_t *)0x10000000UL)
#define UART_LSR 5
#define UART_TX_READY 0x20U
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

static struct rv_memory boot_map;

static void print_ranges(const char *label, const struct rv_ranges *ranges) {
    for (unsigned i = 0; i < ranges->count; ++i) {
        print(label);
        hex(ranges->items[i].start);
        print("..");
        hex(ranges->items[i].end);
        print("\n");
    }
}

static void discover_memory(uintptr_t dtb) {
    /* OpenSBI supplies a readable pointer in the virt DTB placement window.
     * Only the platform envelope is trusted, not sizes declared by the blob. */
    uintptr_t end = (uintptr_t)__stack_top;
    if ((dtb & 7U) || dtb < end || dtb >= 0x100000000ULL) fail("DTB");
    size_t window = RV_DTB_LIMIT - (dtb & (RV_DTB_LIMIT - 1U));
    const char *err = rv_memory_map(&boot_map, (const void *)dtb, window, dtb, end);
    if (err) {
        print("RV1: FAIL ");
        print(err);
        print("\n");
        shutdown(1);
    }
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
    discover_memory(dtb);
    char buf[8];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "CZK", 3);
    memmove(buf + 1, buf, 3);
    if (memcmp(buf, "CCZK\0\0\0", sizeof(buf)) != 0) fail("LIBK");
    if (!rv_probe_trap()) fail("TRAP");
    print("RV0: STACK BSS DTB LIBK TRAP OK\n");
    print("RV1: dtb_bytes=");
    hex(boot_map.dtb_size);
    print("\n");
    print_ranges("RAM      ", &boot_map.ram);
    print_ranges("RESERVED ", &boot_map.reserved);
    print_ranges("USABLE   ", &boot_map.usable);
    print("RV1: pages=");
    hex(boot_map.usable_pages);
    print("\nRV1: RAM RESERVED USABLE OK\n");
    shutdown(0);
}
