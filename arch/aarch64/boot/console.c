/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>

void a64_print(const char *text) {
    while (*text) a64_console_putc(*text++);
}

void a64_hex(uint64_t value) {
    a64_print("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        a64_console_putc("0123456789ABCDEF"[(value >> shift) & 15U]);
}
