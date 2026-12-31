/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>

/* Early console for the tested QEMU virt board only. */
#define UART_DR (*(volatile uint32_t *)0x09000000UL)
#define UART_FR (*(volatile uint32_t *)0x09000018UL)
#define TX_FULL (1U << 5)

static void put_char(char ch) {
    while (UART_FR & TX_FULL) { }
    UART_DR = (uint8_t)ch;
}

void a64_print(const char *text) {
    while (*text) put_char(*text++);
}

void a64_hex(uint64_t value) {
    a64_print("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        put_char("0123456789ABCDEF"[(value >> shift) & 15U]);
}
