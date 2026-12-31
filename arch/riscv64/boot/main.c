/* SPDX-License-Identifier: Apache-2.0 */
#include <kernel/version.h>
#include <libk/memory.h>
#include <stdint.h>
#include "memory.h"
#include "../mm/pmm.h"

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

static struct rv_pmm pmm;

/* QEMU virt enters with translation off. This is not an Sv39 direct map. */
static uint8_t *map_bitmap(uint64_t pa, size_t bytes) {
    (void)bytes;
    return (uint8_t *)(uintptr_t)pa;
}

static _Noreturn void pmm_fail(const char *reason) {
    print("RV2: FAIL ");
    print(reason);
    print("\n");
    shutdown(1);
}

static void report_run(const char *label, struct rv_range r) {
    print(label);
    hex(r.start);
    print("..");
    hex(r.end);
    print("\n");
}

/* Only touch allocated boundary frames, including the bank after the DTB.
 * Avoid forcing the host to back every guest page just for a boot test. */
static void probe_frame(uint64_t pa, uint64_t pattern) {
    if (!pa || (pa & (RV_PAGE_SIZE - 1)) ||
        (pa >= pmm.metadata.start && pa < pmm.metadata.end)) pmm_fail("address");
    for (unsigned i = 0; i < boot_map.usable.count; ++i) {
        struct rv_range r = boot_map.usable.items[i];
        if (pa < r.start || pa >= r.end) continue;
        if (pa == r.start || pa == pmm.metadata.end || pa + RV_PAGE_SIZE == r.end) {
            volatile uint64_t *words = (volatile uint64_t *)(uintptr_t)pa;
            size_t last = RV_PAGE_SIZE / sizeof(*words) - 1;
            words[0] = pa ^ pattern;
            words[last] = ~(pa ^ pattern);
            if (words[0] != (pa ^ pattern) || words[last] != ~(pa ^ pattern))
                pmm_fail("readback");
        }
        return;
    }
    pmm_fail("outside USABLE");
}

/* Emit actual allocations as compact runs. The host compares the complete
 * set of addresses, not just the final counter or the allocator's own map. */
static void exercise_pmm(const char *label, uint64_t pattern) {
    const uint64_t initial = pmm.total;
    struct rv_range run = {0};
    for (uint64_t n = 0; n < initial; ++n) {
        uint64_t pa = rv_pmm_alloc(&pmm);
        if (!pa || pmm.free != initial - n - 1) pmm_fail("allocation");
        probe_frame(pa, pattern);
        if (pa != run.end) {
            if (run.end) report_run(label, run);
            run.start = pa;
        }
        run.end = pa + RV_PAGE_SIZE;
    }
    report_run(label, run);
    if (rv_pmm_alloc(&pmm) || pmm.free) pmm_fail("exhaustion");
    if (!rv_pmm_free(&pmm, pmm.metadata.start) || !rv_pmm_free(&pmm, RV_RAM_BASE) ||
        !rv_pmm_free(&pmm, run.start + 1) || pmm.free) pmm_fail("invalid free");

    /* Only one free page: the retry must return precisely that page. */
    if (rv_pmm_free(&pmm, run.start) || !rv_pmm_free(&pmm, run.start) ||
        pmm.free != 1 || rv_pmm_alloc(&pmm) != run.start || pmm.free)
        pmm_fail("reuse");

    for (unsigned i = 0; i < boot_map.usable.count; ++i) {
        struct rv_range r = boot_map.usable.items[i];
        for (uint64_t pa = r.start; pa < r.end; pa += RV_PAGE_SIZE) {
            if (pa >= pmm.metadata.start && pa < pmm.metadata.end) continue;
            if (rv_pmm_free(&pmm, pa)) pmm_fail("release");
        }
    }
    if (pmm.free != initial) pmm_fail("accounting");
    print("RV2: restored=");
    hex(pmm.free);
    print("\n");
}

static void test_pmm(void) {
    const char *err = rv_pmm_init(&pmm, &boot_map, map_bitmap);
    if (err) pmm_fail(err);
    report_run("BITMAP   ", pmm.metadata);
    print("RV2: free=");
    hex(pmm.free);
    print("\n");
    exercise_pmm("ALLOC1   ", 0x55AA55AA55AA55AAULL);
    exercise_pmm("ALLOC2   ", 0xAA55AA55AA55AA55ULL);
    print("RV2: ALLOC RW OOM INVALID REUSE RELEASE OK\n");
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
    test_pmm();
    shutdown(0);
}
