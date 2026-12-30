/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#include <arch/x86/paging.h>
#include <arch/x86/tss.h>
#include <kernel/assert.h>

#define CR0_PG 0x80000000U
#define CR0_WP 0x00010000U

uint32_t x86_paging_read_root(void)
{
    uint32_t root;
    asm volatile ("mov %%cr3, %0" : "=r"(root) : : "memory");
    return root & X86_PAGING_FRAME_MASK;
}

/* Loading CR3 also invalidates non-global translations on this CPU. */
void x86_paging_load_root(uint32_t root)
{
    KASSERT(root != 0U && (root & X86_PAGING_FLAGS_MASK) == 0U);
    asm volatile ("mov %0, %%cr3" : : "r"(root) : "memory");
}

void x86_paging_enable(uint32_t root)
{
    uint32_t cr0;
    tss_set_double_fault_root(root);
    x86_paging_load_root(root);
    asm volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= CR0_PG | CR0_WP;
    asm volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");
}

uint8_t x86_paging_wp_enabled(void)
{
    uint32_t cr0;
    asm volatile ("mov %%cr0, %0" : "=r"(cr0));
    return (uint8_t)((cr0 & CR0_WP) != 0U);
}

uintptr_t x86_paging_fault_address(void)
{
    uint32_t address;
    asm volatile ("mov %%cr2, %0" : "=r"(address) : : "memory");
    return address;
}
