/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#include <arch/x86/tlb.h>
#include <arch/x86/paging.h>

void x86_tlb_invalidate_page(uintptr_t address)
{
    asm volatile ("invlpg (%0)" : : "r"(address) : "memory");
}

void x86_tlb_invalidate_range(uintptr_t start, uint32_t page_count)
{
    for (uint32_t i = 0U; i < page_count; ++i) {
        x86_tlb_invalidate_page(start + (uintptr_t)i * X86_PAGING_PAGE_SIZE);
    }
}
