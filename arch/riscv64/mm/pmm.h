/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RV_PMM_H
#define RV_PMM_H

#include "../boot/memory.h"

/* Single hart, interrupts masked. Only the bitmap needs a permanent mapping.
 * One bit per logical page, no storage for gaps in the physical address space. */
struct rv_pmm {
    struct rv_ranges frames;
    struct rv_range metadata;
    uint8_t *bits;
    uint64_t total, free, hint;
};

/* Supply writable storage for the selected physical span, or NULL on failure.
 * Call once on an empty allocator with an RV1 map. Returns NULL on success. */
typedef uint8_t *(*rv_map_bitmap_fn)(uint64_t pa, size_t bytes);
const char *rv_pmm_init(struct rv_pmm *p, const struct rv_memory *map,
                        rv_map_bitmap_fn map_bitmap);

/* Zero means exhausted/uninitialized. Returned frames are not zero-filled. */
uint64_t rv_pmm_alloc(struct rv_pmm *p);
/* Return 0 on success; reject invalid or already-free frames without mutation. */
int rv_pmm_free(struct rv_pmm *p, uint64_t pa);

#endif
