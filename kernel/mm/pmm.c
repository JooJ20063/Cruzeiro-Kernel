
/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <kernel/pmm.h>
#include <kernel/multiboot2.h>
#include <kernel/irq_guard.h>

#define PMM_MAX_MEMORY       ARCH_MM_PHYS_LIMIT
#define PMM_MAX_FRAMES       (PMM_MAX_MEMORY / PMM_FRAME_SIZE)
#define PMM_BITMAP_SIZE      (PMM_MAX_FRAMES / 8U)

#define PMM_LOW_MEMORY       ARCH_MM_LOW_RESERVED_END
#define PMM_TABLE_FRAME_LIMIT ARCH_MM_TABLE_FRAME_LIMIT

_Static_assert(PMM_FRAME_SIZE != 0U &&
    (PMM_FRAME_SIZE & (PMM_FRAME_SIZE - 1U)) == 0U,
    "PMM frame size must be a nonzero power of two");
_Static_assert(PMM_MAX_MEMORY % PMM_FRAME_SIZE == 0U &&
    PMM_MAX_FRAMES % 8U == 0U,
    "PMM bitmap must cover the selected physical address range");
_Static_assert(PMM_LOW_MEMORY % PMM_FRAME_SIZE == 0U &&
    PMM_TABLE_FRAME_LIMIT % PMM_FRAME_SIZE == 0U &&
    PMM_LOW_MEMORY < PMM_TABLE_FRAME_LIMIT &&
    PMM_TABLE_FRAME_LIMIT <= PMM_MAX_MEMORY,
    "PMM low and table frame bounds must be aligned and ordered");

/*
 * Frame state invariants (used, reserved, table, user):
 * FREE:       0,0,0,0
 * ALLOCATED:  1,0,0,0
 * RESERVED:   1,1,0,0
 * PAGE_TABLE: 1,0,1,0
 * USER_OWNED: 1,0,0,1
 */

static uint8_t frame_bitmap[PMM_BITMAP_SIZE];
static uint8_t reserved_bitmap[PMM_BITMAP_SIZE];
static uint8_t table_frame_bitmap[PMM_BITMAP_SIZE];
static uint8_t user_frame_bitmap[PMM_BITMAP_SIZE];

static uint32_t total_frames;
static uint32_t free_frames;


/* =========================================================
 * Bitmap operations
 * ========================================================= */

static void set_bit(uint8_t *bitmap, uint32_t frame)
{
    bitmap[frame / 8U] |=
        (uint8_t)(1U << (frame % 8U));
}

static void clear_bit(uint8_t *bitmap, uint32_t frame)
{
    bitmap[frame / 8U] &=
        (uint8_t)~(1U << (frame % 8U));
}

static uint8_t test_bit(
    const uint8_t *bitmap,
    uint32_t frame
)
{
    return (uint8_t)(
        (bitmap[frame / 8U] &
         (1U << (frame % 8U))) != 0U
    );
}


/* =========================================================
 * Frame state management
 * ========================================================= */

static void pmm_reset(uint32_t memory_top_bytes)
{
    if (memory_top_bytes > PMM_MAX_MEMORY) {
        memory_top_bytes = PMM_MAX_MEMORY;
    }

    total_frames = memory_top_bytes / PMM_FRAME_SIZE;
    free_frames = 0U;

    for (uint32_t i = 0U; i < PMM_BITMAP_SIZE; ++i) {
        frame_bitmap[i] = 0xFFU;
        reserved_bitmap[i] = 0xFFU;
        table_frame_bitmap[i] = 0x00U;
        user_frame_bitmap[i] = 0x00U;
    }
}

static void pmm_reserve_frame(uint32_t frame)
{
    if (frame >= total_frames) {
        return;
    }

    if (!test_bit(frame_bitmap, frame)) {
        set_bit(frame_bitmap, frame);
        --free_frames;
    }

    set_bit(reserved_bitmap, frame);
    clear_bit(table_frame_bitmap, frame);
    clear_bit(user_frame_bitmap, frame);
}

/*
 * Initialization only.
 *
 * Releases a frame declared available by the boot memory
 * map. Must not be called after runtime allocation begins.
 */
static void pmm_make_frame_available(uint32_t frame)
{
    if (frame >= total_frames) {
        return;
    }

    if (test_bit(frame_bitmap, frame)) {
        clear_bit(frame_bitmap, frame);
        ++free_frames;
    }

    clear_bit(reserved_bitmap, frame);
    clear_bit(table_frame_bitmap, frame);
    clear_bit(user_frame_bitmap, frame);
}

static uint8_t pmm_valid_frame_address(uint32_t addr)
{
    if ((addr % PMM_FRAME_SIZE) != 0U) {
        return 0U;
    }

    if (addr == 0U) {
        return 0U;
    }

    return (uint8_t)(
        addr / PMM_FRAME_SIZE < total_frames
    );
}


/* =========================================================
 * Physical memory ranges
 * ========================================================= */

/*
 * All ranges use half-open intervals: [start, end).
 *
 * Reservation rounds outward.
 * Availability rounds inward.
 */
static void pmm_mark_range(
    uint64_t start,
    uint64_t end,
    uint8_t reserved
)
{
    const uint64_t limit =
        (uint64_t)total_frames * PMM_FRAME_SIZE;

    const uint64_t mask =
        (uint64_t)PMM_FRAME_SIZE - 1U;

    if (start >= end || start >= limit) {
        return;
    }

    if (end > limit) {
        end = limit;
    }

    if (reserved) {
        start &= ~mask;
        end = (end + mask) & ~mask;
    } else {
        start = (start + mask) & ~mask;
        end &= ~mask;
    }

    for (uint64_t addr = start;
         addr < end;
         addr += PMM_FRAME_SIZE) {

        uint32_t frame =
            (uint32_t)(addr / PMM_FRAME_SIZE);

        if (reserved) {
            pmm_reserve_frame(frame);
        } else {
            pmm_make_frame_available(frame);
        }
    }
}

/*
 * Computes the end of a physical range without allowing
 * an overflowing uint64_t addition to wrap around.
 */
static uint64_t pmm_range_end(
    uint64_t start,
    uint64_t length
)
{
    if (length > UINT64_MAX - start) {
        return UINT64_MAX;
    }

    return start + length;
}


/* =========================================================
 * Multiboot2 validation
 * ========================================================= */

static uint8_t pmm_mb_validate(
    uintptr_t base,
    uintptr_t *info_end
)
{
    if (base == 0U || (base & 7U) != 0U) {
        return 0U;
    }

    if (base > UINTPTR_MAX - 8U) {
        return 0U;
    }

    uint32_t size = *(const uint32_t *)base;

    if (size < 16U || (size & 7U) != 0U) {
        return 0U;
    }

    if ((uintptr_t)size > UINTPTR_MAX - base) {
        return 0U;
    }

    *info_end = base + (uintptr_t)size;

    return 1U;
}

static uint8_t pmm_mb_validate_tag(
    const struct multiboot2_tag *tag,
    uintptr_t info_end
)
{
    uintptr_t addr = (uintptr_t)tag;

    if (addr > info_end ||
        info_end - addr < sizeof(*tag)) {

        return 0U;
    }

    if (tag->size < sizeof(*tag)) {
        return 0U;
    }

    if ((uintptr_t)tag->size > info_end - addr) {
        return 0U;
    }

    return 1U;
}

static uintptr_t pmm_mb_next_tag(
    const struct multiboot2_tag *tag
)
{
    uintptr_t end =
        (uintptr_t)tag + tag->size;

    if (end > UINTPTR_MAX - 7U) {
        return 0U;
    }

    return (end + 7U) & ~(uintptr_t)7U;
}

static uint8_t pmm_mb_validate_mmap(
    const struct multiboot2_tag_mmap *mmap
)
{
    if (mmap->size < sizeof(*mmap)) {
        return 0U;
    }

    if (mmap->entry_size <
        sizeof(struct multiboot2_mmap_entry)) {

        return 0U;
    }

    if (mmap->entry_version != 0U) {
        return 0U;
    }

    uint32_t payload =
        mmap->size - (uint32_t)sizeof(*mmap);

    if ((payload % mmap->entry_size) != 0U) {
        return 0U;
    }

    return 1U;
}


/* =========================================================
 * Multiboot2 memory discovery
 * ========================================================= */

enum pmm_mb_pass {
    PMM_MB_DISCOVER,
    PMM_MB_AVAILABLE,
    PMM_MB_RESERVED
};

static void pmm_mb_process_mmap(
    const struct multiboot2_tag_mmap *mmap,
    enum pmm_mb_pass pass,
    uint32_t *max_addr
)
{
    uint32_t offset = (uint32_t)sizeof(*mmap);

    while (offset < mmap->size) {

        const struct multiboot2_mmap_entry *entry =
            (const struct multiboot2_mmap_entry *)(
                (const uint8_t *)mmap + offset
            );

        uint64_t start = entry->addr;

        uint64_t end = pmm_range_end(
            start,
            entry->len
        );

        if (end > PMM_MAX_MEMORY) {
            end = PMM_MAX_MEMORY;
        }

        if (start < end) {
            switch (pass) {

            case PMM_MB_DISCOVER:

                if (entry->type ==
                    MULTIBOOT2_MMAP_AVAILABLE) {

                    if (end > *max_addr) {
                        *max_addr = (uint32_t)end;
                    }
                }

                break;

            case PMM_MB_AVAILABLE:

                if (entry->type ==
                    MULTIBOOT2_MMAP_AVAILABLE) {

                    pmm_mark_range(start, end, 0U);
                }

                break;

            case PMM_MB_RESERVED:

                if (entry->type !=
                    MULTIBOOT2_MMAP_AVAILABLE) {

                    pmm_mark_range(start, end, 1U);
                }

                break;
            }
        }

        offset += mmap->entry_size;
    }
}

static uint8_t pmm_mb_walk(
    uintptr_t base,
    uintptr_t info_end,
    enum pmm_mb_pass pass,
    uint32_t *max_addr
)
{
    uintptr_t cursor = base + 8U;

    uint8_t found_mmap = 0U;

    while (cursor < info_end) {

        const struct multiboot2_tag *tag =
            (const struct multiboot2_tag *)cursor;

        if (!pmm_mb_validate_tag(tag, info_end)) {
            return 0U;
        }

        if (tag->type == MULTIBOOT2_TAG_END) {

            if (tag->size != 8U ||
                info_end - cursor != 8U) {

                return 0U;
            }

            return found_mmap;
        }

        if (tag->type == MULTIBOOT2_TAG_MMAP) {

            const struct multiboot2_tag_mmap *mmap =
                (const struct multiboot2_tag_mmap *)tag;

            if (!pmm_mb_validate_mmap(mmap)) {
                return 0U;
            }

            found_mmap = 1U;

            pmm_mb_process_mmap(
                mmap,
                pass,
                max_addr
            );
        }

        if (tag->type == MULTIBOOT2_TAG_MODULE) {

            if (tag->size <
                sizeof(struct multiboot2_tag_module)) {

                return 0U;
            }

            const struct multiboot2_tag_module *module =
                (const struct multiboot2_tag_module *)tag;

            if (module->mod_end < module->mod_start) {
                return 0U;
            }

            if (pass == PMM_MB_RESERVED) {

                pmm_mark_range(
                    module->mod_start,
                    module->mod_end,
                    1U
                );
            }
        }

        uintptr_t next = pmm_mb_next_tag(tag);

        if (next <= cursor || next > info_end) {
            return 0U;
        }

        cursor = next;
    }

    /* A valid Multiboot2 structure must end with an END tag. */
    return 0U;
}


/* =========================================================
 * Public initialization
 * ========================================================= */

/*
 * Legacy contiguous-memory initialization.
 *
 * The caller is responsible for ensuring that the
 * supplied physical memory range is actually usable.
 *
 * Kept for compatibility with the experimental x86_64
 * initialization and standalone testing.
 */
void pmm_init(uint32_t memory_top_bytes)
{
    pmm_reset(memory_top_bytes);

    pmm_mark_range(
        PMM_LOW_MEMORY,
        (uint64_t)total_frames * PMM_FRAME_SIZE,
        0U
    );
}

void pmm_init_from_multiboot(
    uint32_t mb_info_addr,
    uintptr_t kernel_start,
    uintptr_t kernel_end
)
{
    uintptr_t base = (uintptr_t)mb_info_addr;
    uintptr_t info_end;
    uint32_t max_addr = 0U;

    /*
     * Fail closed: no physical memory is made available
     * until the boot information has been validated.
     */
    pmm_reset(0U);

    if (kernel_start >= kernel_end) {
        return;
    }

    if (!pmm_mb_validate(base, &info_end)) {
        return;
    }

    /*
     * Pass 1: validate tags and determine the upper limit
     * of manageable physical memory.
     */
    if (!pmm_mb_walk(
            base,
            info_end,
            PMM_MB_DISCOVER,
            &max_addr)) {

        return;
    }

    if (max_addr == 0U) {
        return;
    }

    pmm_reset(max_addr);

    /*
     * Pass 2: release only complete frames inside
     * explicitly available memory ranges.
     */
    if (!pmm_mb_walk(
            base,
            info_end,
            PMM_MB_AVAILABLE,
            &max_addr)) {

        pmm_reset(0U);
        return;
    }

    /*
     * Pass 3: reservations override available regions,
     * regardless of their ordering in the memory map.
     */
    if (!pmm_mb_walk(
            base,
            info_end,
            PMM_MB_RESERVED,
            &max_addr)) {

        pmm_reset(0U);
        return;
    }

    /* Real mode, firmware and legacy hardware regions. */
    pmm_mark_range(0U, PMM_LOW_MEMORY, 1U);

    /* Kernel image, including its static PMM bitmaps. */
    pmm_mark_range(kernel_start, kernel_end, 1U);

    /* Multiboot2 information structure. */
    pmm_mark_range(base, info_end, 1U);
}


/* =========================================================
 * Unified frame allocation
 * ========================================================= */

static uint32_t pmm_alloc_range_locked(
    uint32_t first,
    uint32_t last,
    uint8_t page_table
)
{
    if (free_frames == 0U) {
        return 0U;
    }

    if (last > total_frames) {
        last = total_frames;
    }

    if (first >= last) {
        return 0U;
    }

    for (uint32_t frame = first;
         frame < last;
         ++frame) {

        if (test_bit(frame_bitmap, frame)) {
            continue;
        }

        if (test_bit(reserved_bitmap, frame)) {
            continue;
        }

        set_bit(frame_bitmap, frame);
        clear_bit(user_frame_bitmap, frame);

        if (page_table) {
            set_bit(table_frame_bitmap, frame);
        } else {
            clear_bit(table_frame_bitmap, frame);
        }

        --free_frames;

        return frame * PMM_FRAME_SIZE;
    }

    return 0U;
}

static uint32_t pmm_alloc_range(uint32_t first, uint32_t last, uint8_t page_table)
{
    uintptr_t irq = irq_guard_enter();
    uint32_t frame = pmm_alloc_range_locked(first, last, page_table);
    irq_guard_leave(irq);
    return frame;
}

uint32_t pmm_alloc_frame(void)
{
    return pmm_alloc_range(
        0U,
        total_frames,
        0U
    );
}

uint32_t pmm_alloc_frame_below(uint32_t limit_addr)
{
    return pmm_alloc_range(
        0U,
        limit_addr / PMM_FRAME_SIZE,
        0U
    );
}

uint32_t pmm_alloc_frame_above(uint32_t min_addr)
{
    uint32_t first = min_addr / PMM_FRAME_SIZE;

    if ((min_addr % PMM_FRAME_SIZE) != 0U) {
        ++first;
    }

    return pmm_alloc_range(
        first,
        total_frames,
        0U
    );
}

uint32_t pmm_alloc_table_frame(void)
{
    return pmm_alloc_range(
        0U,
        PMM_TABLE_FRAME_LIMIT / PMM_FRAME_SIZE,
        1U
    );
}


/* =========================================================
 * Frame deallocation
 * ========================================================= */

static void pmm_release_frame_locked(
    uint32_t frame_addr,
    uint8_t page_table,
    uint8_t user_owned
)
{
    if (!pmm_valid_frame_address(frame_addr)) {
        return;
    }

    uint32_t frame = frame_addr / PMM_FRAME_SIZE;

    /* Permanently reserved frames cannot be released. */
    if (test_bit(reserved_bitmap, frame)) {
        return;
    }

    /* Ignore duplicate frees. */
    if (!test_bit(frame_bitmap, frame)) {
        return;
    }

    /*
     * Prevent ordinary frames from being released as
     * page tables and vice versa.
     */
    if (test_bit(table_frame_bitmap, frame) != page_table ||
        test_bit(user_frame_bitmap, frame) != user_owned) {
        return;
    }

    clear_bit(table_frame_bitmap, frame);
    clear_bit(user_frame_bitmap, frame);
    clear_bit(frame_bitmap, frame);

    ++free_frames;
}

void pmm_free_frame(uint32_t frame_addr)
{
    uintptr_t irq = irq_guard_enter();
    pmm_release_frame_locked(frame_addr, 0U, 0U);
    irq_guard_leave(irq);
}

void pmm_free_table_frame(uint32_t frame_addr)
{
    uintptr_t irq = irq_guard_enter();
    pmm_release_frame_locked(frame_addr, 1U, 0U);
    irq_guard_leave(irq);
}

/* Transfer an allocated ordinary frame to one private userspace mapping. */
int pmm_claim_user_frame(uint32_t frame_addr)
{
    uintptr_t irq = irq_guard_enter();
    int result = -1;
    if (pmm_valid_frame_address(frame_addr)) {
        uint32_t frame = frame_addr / PMM_FRAME_SIZE;
        if (test_bit(frame_bitmap, frame) &&
            !test_bit(reserved_bitmap, frame) &&
            !test_bit(table_frame_bitmap, frame) &&
            !test_bit(user_frame_bitmap, frame)) {
            set_bit(user_frame_bitmap, frame);
            result = 0;
        }
    }
    irq_guard_leave(irq);
    return result;
}

/* Cancel a claim after failed publication without freeing caller-owned data. */
int pmm_unclaim_user_frame(uint32_t frame_addr)
{
    uintptr_t irq = irq_guard_enter();
    int result = -1;
    if (pmm_valid_frame_address(frame_addr)) {
        uint32_t frame = frame_addr / PMM_FRAME_SIZE;
        if (test_bit(user_frame_bitmap, frame)) {
            clear_bit(user_frame_bitmap, frame);
            result = 0;
        }
    }
    irq_guard_leave(irq);
    return result;
}

void pmm_free_user_frame(uint32_t frame_addr)
{
    uintptr_t irq = irq_guard_enter();
    pmm_release_frame_locked(frame_addr, 0U, 1U);
    irq_guard_leave(irq);
}

uint8_t pmm_is_user_frame(uint32_t frame_addr)
{
    if (!pmm_valid_frame_address(frame_addr)) {
        return 0U;
    }
    return test_bit(user_frame_bitmap, frame_addr / PMM_FRAME_SIZE);
}

uint8_t pmm_is_table_frame(uint32_t frame_addr)
{
    if (!pmm_valid_frame_address(frame_addr)) {
        return 0U;
    }

    return test_bit(
        table_frame_bitmap,
        frame_addr / PMM_FRAME_SIZE
    );
}


/* =========================================================
 * Statistics
 * ========================================================= */

uint32_t pmm_free_frame_count(void)
{
    return free_frames;
}

uint32_t pmm_total_frame_count(void)
{
    return total_frames;
}







