/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>
#include <kernel/version.h>
#include <libk/memory.h>

_Static_assert(sizeof(uintptr_t) == 8, "A0 requires LP64");
extern char __stack_top[], a64_vectors[];
volatile uint64_t a64_bss_witness;
volatile uint64_t a64_trap_seen;

static _Noreturn void fail(const char *reason) {
    a64_print("A0: FAIL ");
    a64_print(reason);
    a64_print("\n");
    a64_poweroff();
}

_Noreturn void a64_boot(uintptr_t initial_sp) {
    uintptr_t el, vbar;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    __asm__ volatile("mrs %0, vbar_el1" : "=r"(vbar));
    a64_print("[INF] " CZK_NAME " " CZK_VERSION " (" CZK_SHORT_NAME "_" CZK_ARCH ")\n");
    if (el != 4) fail("EL1");
    if (initial_sp != (uintptr_t)__stack_top || (initial_sp & 15U)) fail("STACK");
    if (a64_bss_witness || a64_trap_seen) fail("BSS");
    if (vbar != (uintptr_t)a64_vectors) fail("VBAR");
    uint32_t size = a64_dtb_size();
    if (!size) fail("DTB");
    a64_print("[INF] EL1 sp=");
    a64_hex(initial_sp);
    a64_print(" vbar=");
    a64_hex(vbar);
    a64_print(" dtb_bytes=");
    a64_hex(size);
    a64_print("\n");

    char buf[4];
    memcpy(buf, "CZK", sizeof(buf));
    if (memcmp(buf, "CZK", sizeof(buf))) fail("LIBK");
    a64_probe();
    if (a64_trap_seen != 1) fail("TRAP");
    a64_print("A0: EL1 STACK BSS DTB UART TRAP OK\n");
    a64_poweroff();
}
