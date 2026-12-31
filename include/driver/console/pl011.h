/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DRIVER_CONSOLE_PL011_H
#define DRIVER_CONSOLE_PL011_H

#include <stdint.h>

/* Blocking early output. The caller supplies a mapped, enabled 32-bit UART. */
void pl011_putc(uintptr_t base, uint8_t byte);

#endif
