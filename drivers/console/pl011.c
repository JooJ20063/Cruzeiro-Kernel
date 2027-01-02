/* SPDX-License-Identifier: Apache-2.0 */
#include <driver/console/pl011.h>

#define PL011_DR   0x00U
#define PL011_FR   0x18U
#define PL011_TXFF (1U << 5)

void pl011_putc(uintptr_t base, uint8_t byte) {
    const volatile uint32_t *flags = (const volatile uint32_t *)(base + PL011_FR);
    volatile uint32_t *data = (volatile uint32_t *)(base + PL011_DR);

    while (*flags & PL011_TXFF) { }
    *data = byte;
}
