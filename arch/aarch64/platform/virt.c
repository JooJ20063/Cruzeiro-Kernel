/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>
#include <driver/console/pl011.h>

/* Early console on QEMU virt, before device discovery or the MMU. */
#define VIRT_PL011_BASE 0x09000000UL

void a64_console_putc(char ch) {
    pl011_putc(VIRT_PL011_BASE, (uint8_t)ch);
}
