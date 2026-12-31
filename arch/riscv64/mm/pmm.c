/* SPDX-License-Identifier: Apache-2.0 */
#include "pmm.h"
#include <libk/memory.h>

#define PAGE_MASK (RV_PAGE_SIZE - 1)
_Static_assert(RV_PAGE_SIZE == 4096, "RV2 requires 4 KiB frames");

static uint64_t pages(struct rv_range r) {
    return (r.end - r.start) / RV_PAGE_SIZE;
}

/* Check eligibility before writing anything to physical RAM. */
static int eligible(const struct rv_memory *map, struct rv_range r) {
    if (r.start < RV_KERNEL_BASE || r.start >= r.end ||
        ((r.start | r.end) & PAGE_MASK)) return 0;
    for (unsigned i = 0; i < map->reserved.count; ++i) {
        struct rv_range hole = map->reserved.items[i];
        if (hole.start < r.end && r.start < hole.end) return 0;
    }
    for (unsigned i = 0; i < map->ram.count; ++i) {
        struct rv_range bank = map->ram.items[i];
        if (bank.start <= r.start && r.end <= bank.end) return 1;
    }
    return 0;
}

const char *rv_pmm_init(struct rv_pmm *p, const struct rv_memory *map,
                        rv_map_bitmap_fn map_bitmap) {
    if (!p || p->bits) return "PMM state";
    if (!map || !map_bitmap || map->usable.count > RV_RANGE_LIMIT ||
        map->ram.count > RV_RANGE_LIMIT || map->reserved.count > RV_RANGE_LIMIT)
        return "PMM map";

    uint64_t count = 0, end = 0;
    for (unsigned i = 0; i < map->usable.count; ++i) {
        struct rv_range r = map->usable.items[i];
        if (r.start < end || !eligible(map, r)) return "PMM range";
        count += pages(r);
        end = r.end;
    }
    /* Disjoint, aligned intervals bound count to fewer than 2^52 pages.
     * Size against RV1's entire pool, then remove the bitmap's own pages. */
    if (!count || count != map->usable_pages) return "PMM count";
    uint64_t bytes = ((count + 7) / 8 + PAGE_MASK) & ~PAGE_MASK;
    if (bytes > (size_t)-1 || bytes / RV_PAGE_SIZE >= count) return "PMM size";

    struct rv_pmm next = {0};
    for (unsigned i = 0; i < map->usable.count; ++i) {
        struct rv_range r = map->usable.items[i];
        if (!next.metadata.start && r.end - r.start >= bytes) {
            next.metadata = (struct rv_range){r.start, r.start + bytes};
            r.start += bytes;
        }
        if (r.start != r.end) next.frames.items[next.frames.count++] = r;
    }
    if (!next.metadata.start) return "PMM contiguous bitmap";
    next.bits = map_bitmap(next.metadata.start, (size_t)bytes);
    if (!next.bits) return "PMM mapping";
    memset(next.bits, 0, (size_t)bytes);
    next.total = next.free = count - bytes / RV_PAGE_SIZE;
    *p = next;
    return NULL;
}

static uint8_t mask(uint64_t index) {
    return (uint8_t)(1U << (index & 7));
}

uint64_t rv_pmm_alloc(struct rv_pmm *p) {
    if (!p || !p->free) return 0;
    /* All bits below hint are in use. A release lowers it if necessary. */
    uint64_t index = p->hint;
    while (index < p->total && (p->bits[index / 8] & mask(index))) ++index;
    if (index == p->total) return 0;
    uint64_t offset = index;
    for (unsigned i = 0; i < p->frames.count; ++i) {
        struct rv_range r = p->frames.items[i];
        if (offset < pages(r)) {
            p->bits[index / 8] |= mask(index);
            p->hint = index + 1;
            --p->free;
            return r.start + offset * RV_PAGE_SIZE;
        }
        offset -= pages(r);
    }
    return 0;
}

int rv_pmm_free(struct rv_pmm *p, uint64_t pa) {
    if (!p || !p->bits || (pa & PAGE_MASK)) return -1;
    uint64_t index = 0;
    for (unsigned i = 0; i < p->frames.count; ++i) {
        struct rv_range r = p->frames.items[i];
        if (pa < r.start) return -1;
        if (pa < r.end) {
            index += (pa - r.start) / RV_PAGE_SIZE;
            if (!(p->bits[index / 8] & mask(index))) return -1;
            p->bits[index / 8] &= (uint8_t)~mask(index);
            if (index < p->hint) p->hint = index;
            ++p->free;
            return 0;
        }
        index += pages(r);
    }
    return -1;
}
