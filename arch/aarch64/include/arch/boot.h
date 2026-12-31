/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ARCH_AARCH64_BOOT_H
#define ARCH_AARCH64_BOOT_H

#include <stdint.h>

void a64_console_putc(char ch);
void a64_print(const char *text);
void a64_hex(uint64_t value);
uint32_t a64_dtb_size(void);
void a64_probe(void);
_Noreturn void a64_poweroff(void);
_Noreturn void a64_fatal(uint64_t esr, uintptr_t elr, uintptr_t far);
_Noreturn void a64_boot(uintptr_t initial_sp);

#endif
