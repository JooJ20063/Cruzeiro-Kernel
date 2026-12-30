
/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <arch/mm_layout.h>

#define PMM_FRAME_SIZE ARCH_MM_PAGE_SIZE

/*
 * Initialize the PMM using a contiguous physical range.
 *
 * Intended for controlled environments and legacy
 * initialization paths.
 */
void pmm_init(uint32_t memory_top_bytes);

/*
 * Initialize the PMM from Multiboot2 information.
 *
 * Invalid boot information leaves the allocator
 * in an empty state.
 */
void pmm_init_from_multiboot(
    uint32_t mb_info_addr,
    uintptr_t kernel_start,
    uintptr_t kernel_end
);

/*
 * Allocate one physical frame.
 *
 * Returns an aligned physical address or zero on failure.
 */
uint32_t pmm_alloc_frame(void);

/*
 * Allocate a frame entirely below limit_addr.
 */
uint32_t pmm_alloc_frame_below(uint32_t limit_addr);

/*
 * Allocate a frame starting at or above min_addr.
 */
uint32_t pmm_alloc_frame_above(uint32_t min_addr);

/*
 * Release a previously allocated ordinary frame.
 *
 * Invalid, reserved, misaligned, page-table, user-owned and already
 * free frames are ignored.
 */
void pmm_free_frame(uint32_t frame_addr);

/*
 * Allocate a frame dedicated to paging structures.
 */
uint32_t pmm_alloc_table_frame(void);

/*
 * Release a previously allocated page-table frame.
 */
void pmm_free_table_frame(uint32_t frame_addr);

/*
 * Return nonzero if the address identifies an allocated
 * page-table frame.
 */
uint8_t pmm_is_table_frame(uint32_t frame_addr);

/*
 * Exclusive private user mapping ownership. Claim transfers an ordinary
 * allocation to VMM ownership; unclaim cancels a failed publication without
 * freeing data; free_user_frame is valid only after detaching its sole PTE.
 * All invalid operations are rejected without changing the frame state.
 * Sharing/COW and per-process accounting are not implemented by this API.
 */
int pmm_claim_user_frame(uint32_t frame_addr);
int pmm_unclaim_user_frame(uint32_t frame_addr);
void pmm_free_user_frame(uint32_t frame_addr);
uint8_t pmm_is_user_frame(uint32_t frame_addr);

/*
 * Return the number of currently available frames.
 */
uint32_t pmm_free_frame_count(void);

/*
 * Return the size of the managed physical address space
 * in frames, including unavailable and reserved frames.
 */
uint32_t pmm_total_frame_count(void);

