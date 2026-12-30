/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>

/* Install and verify the linked image's effective page permissions. */
void x86_protect_boot_sections(void);
/* Idle diagnostic: verify the kernel and a fresh borrowed address space. */
int x86_test_boot_protection(void);

uint8_t x86_is_boot_stack_guard(uintptr_t address);
