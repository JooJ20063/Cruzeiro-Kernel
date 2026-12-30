/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

typedef struct {
    uint32_t free_frames;
    uint32_t mapped_bytes;
    uint32_t used_bytes;
} mm_account_t;

/* At quiescent endpoints with the same set of live allocations, the only
 * permitted change is retention of heap pages. Use widened arithmetic,
 * so unsigned subtraction cannot mask loss or an unexpected gain. */
enum {
    MM_ACCOUNT_OK = 0,
    MM_ACCOUNT_BAD_GEOMETRY = 1,
    MM_ACCOUNT_FRAME_DELTA = 2,
    MM_ACCOUNT_HEAP_DELTA = 4
};

static inline unsigned mm_account_compare(mm_account_t before, mm_account_t after,
                                          uint32_t page_size)
{
    if (page_size == 0U || before.mapped_bytes % page_size ||
        after.mapped_bytes % page_size || before.used_bytes > before.mapped_bytes ||
        after.used_bytes > after.mapped_bytes) return MM_ACCOUNT_BAD_GEOMETRY;

    unsigned rc = MM_ACCOUNT_OK;
    if ((uint64_t)before.free_frames + before.mapped_bytes / page_size !=
        (uint64_t)after.free_frames + after.mapped_bytes / page_size) {
        rc |= MM_ACCOUNT_FRAME_DELTA;
    }
    if (before.used_bytes != after.used_bytes) rc |= MM_ACCOUNT_HEAP_DELTA;
    return rc;
}
