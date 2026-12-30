/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

/* Legacy i386 non-PAE, 4 KiB pages, two levels. */
#define X86_PAGING_PAGE_SIZE  0x1000U
#define X86_PAGING_ENTRIES    1024U
#define X86_PAGING_FRAME_MASK 0xFFFFF000U
#define X86_PAGING_FLAGS_MASK 0x00000FFFU
#define X86_PAGING_PRESENT    0x001U
#define X86_PAGING_RW         0x002U
#define X86_PAGING_USER       0x004U

static inline uint32_t x86_paging_directory_index(uintptr_t address)
{
    return (uint32_t)(address >> 22);
}

static inline uint32_t x86_paging_table_index(uintptr_t address)
{
    return (uint32_t)((address >> 12) & 0x3FFU);
}

/* Paging-structure frames are directly reachable via the low identity map. */
static inline uint32_t *x86_paging_directory(uint32_t root)
{
    return (uint32_t *)(uintptr_t)(root & X86_PAGING_FRAME_MASK);
}

static inline uint32_t *x86_paging_table(uint32_t *directory, uint32_t index)
{
    if (directory == 0 || index >= X86_PAGING_ENTRIES) return 0;
    uint32_t pde = directory[index];
    if ((pde & X86_PAGING_PRESENT) == 0U) return 0;
    return (uint32_t *)(uintptr_t)(pde & X86_PAGING_FRAME_MASK);
}

/* Register access only; allocation and address-space policy belong to VMM. */
uint32_t x86_paging_read_root(void);
void x86_paging_load_root(uint32_t root);
void x86_paging_enable(uint32_t root);
uint8_t x86_paging_wp_enabled(void);
uintptr_t x86_paging_fault_address(void);
