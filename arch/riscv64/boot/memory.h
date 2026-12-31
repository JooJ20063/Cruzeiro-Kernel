/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RV_BOOT_MEMORY_H
#define RV_BOOT_MEMORY_H

#include <stdint.h>
#include <stddef.h>

#define RV_PAGE_SIZE 4096ULL
#define RV_RAM_BASE 0x80000000ULL
#define RV_KERNEL_BASE 0x80200000ULL
#define RV_DTB_LIMIT 0x200000U
#define RV_RANGE_LIMIT 32U

/* All intervals are physical, sorted and half-open. */
struct rv_range {
    uint64_t start, end;
};

struct rv_ranges {
    struct rv_range items[RV_RANGE_LIMIT];
    unsigned count;
};

struct rv_memory {
    struct rv_ranges ram, reserved, usable;
    uint64_t usable_pages;
    uint32_t dtb_size;
};

/* The caller supplies readable bytes, not a size taken from the FDT header.
 * Returns NULL on success; on error no usable pages are published. */
const char *rv_memory_map(struct rv_memory *out, const void *blob, size_t bytes,
                          uint64_t dtb_pa, uint64_t kernel_end);

#endif
