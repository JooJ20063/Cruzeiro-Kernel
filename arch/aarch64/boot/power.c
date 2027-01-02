/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>

/* virt without EL2: PSCI SYSTEM_OFF via HVC. */
_Noreturn void a64_poweroff(void) {
    register uintptr_t fn __asm__("x0") = 0x84000008U;
    __asm__ volatile("dsb sy; hvc #0" : "+r"(fn) : : "memory");
    a64_print("A0: PSCI SYSTEM_OFF failed\n");
    for (;;) __asm__ volatile("wfi");
}
