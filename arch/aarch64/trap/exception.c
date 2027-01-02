/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>

_Noreturn void a64_fatal(uint64_t esr, uintptr_t elr, uintptr_t far) {
    a64_print("A0: unexpected exception ESR_EL1=");
    a64_hex(esr);
    a64_print(" ELR_EL1=");
    a64_hex(elr);
    a64_print(" FAR_EL1=");
    a64_hex(far);
    a64_print("\n");
    a64_poweroff();
}
