/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

/* Local CPU only. Call after publishing the final page-table entries.
 * Inactive roots get a fresh non-global TLB when CR3 is next loaded.
 * No SMP shootdown, PCID or global-page policy is implemented here. */
void x86_tlb_invalidate_page(uintptr_t address);
void x86_tlb_invalidate_range(uintptr_t start, uint32_t page_count);
