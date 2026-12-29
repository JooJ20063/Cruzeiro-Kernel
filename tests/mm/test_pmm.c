
/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <kernel/pmm.h>
#include <kernel/irq_guard.h>
#include <kernel/multiboot2.h>

/* Host model: preserve nesting semantics without executing privileged IRQ ops. */
static uintptr_t irq_enabled = 1U;
uintptr_t irq_guard_enter(void)
{
    uintptr_t before = irq_enabled;
    irq_enabled = 0U;
    return before;
}
void irq_guard_leave(uintptr_t before)
{
    irq_enabled = before;
}

#define MiB (1024U * 1024U)
#define PAGE PMM_FRAME_SIZE

static unsigned passed;
static unsigned failed;
static unsigned assertions;

static int current_test_failed;

#define CHECK(expr)                                      \
    do {                                                 \
        ++assertions;                                    \
        if (!(expr)) {                                   \
            fprintf(stderr,                              \
                    "    FAIL: %s (line %d)\n",           \
                    #expr, __LINE__);                    \
            current_test_failed = 1;                     \
        }                                                \
    } while (0)

#define RUN_TEST(fn)                                     \
    do {                                                 \
        current_test_failed = 0;                         \
        printf("[TEST] %s\n", #fn);                      \
        fn();                                            \
        if (current_test_failed) {                       \
            ++failed;                                    \
            printf("       FAIL\n");                     \
        } else {                                         \
            ++passed;                                    \
            printf("       PASS\n");                     \
        }                                                \
    } while (0)


/* =========================================================
 * Synthetic Multiboot2 information builder
 * ========================================================= */

static _Alignas(8) uint8_t boot_info[4096];

static size_t boot_offset;

static void mb_begin(void)
{
    memset(boot_info, 0, sizeof(boot_info));
    boot_offset = 8U;
}

static void mb_append(const void *data, size_t size)
{
    if (size > sizeof(boot_info) - boot_offset) {
        fprintf(stderr, "Multiboot test buffer overflow\n");
        exit(EXIT_FAILURE);
    }

    memcpy(boot_info + boot_offset, data, size);

    boot_offset += size;
}

static void mb_pad(void)
{
    boot_offset = (boot_offset + 7U) & ~(size_t)7U;

    if (boot_offset > sizeof(boot_info)) {
        exit(EXIT_FAILURE);
    }
}

static void mb_add_mmap(
    const struct multiboot2_mmap_entry *entries,
    uint32_t count
)
{
    struct multiboot2_tag_mmap header = {
        .type = MULTIBOOT2_TAG_MMAP,
        .size = sizeof(header) +
                count * sizeof(*entries),
        .entry_size = sizeof(*entries),
        .entry_version = 0U
    };

    mb_append(&header, sizeof(header));

    mb_append(
        entries,
        count * sizeof(*entries)
    );

    mb_pad();
}

static void mb_add_module(uint32_t start, uint32_t end)
{
    struct multiboot2_tag_module module = {
        .type = MULTIBOOT2_TAG_MODULE,
        .size = sizeof(module) + 1U,
        .mod_start = start,
        .mod_end = end
    };

    const char terminator = '\0';

    mb_append(&module, sizeof(module));
    mb_append(&terminator, sizeof(terminator));

    mb_pad();
}

static void mb_finish(void)
{
    struct multiboot2_tag end = {
        .type = MULTIBOOT2_TAG_END,
        .size = 8U
    };

    mb_append(&end, sizeof(end));

    uint32_t total = (uint32_t)boot_offset;

    memcpy(boot_info, &total, sizeof(total));
}

static void mb_init(
    uintptr_t kernel_start,
    uintptr_t kernel_end
)
{
    uintptr_t addr = (uintptr_t)boot_info;

    /*
     * PMM retains its original 32-bit Multiboot address API.
     * The test executable must therefore place its static
     * boot information buffer below 4 GiB.
     */
    if (addr > UINT32_MAX) {
        fprintf(stderr,
                "Boot buffer above 4 GiB. "
                "Compile with -fno-pie -no-pie.\n");

        exit(EXIT_FAILURE);
    }

    pmm_init_from_multiboot(
        (uint32_t)addr,
        kernel_start,
        kernel_end
    );
}


/* =========================================================
 * Basic allocation
 * ========================================================= */

static void test_initialization(void)
{
    pmm_init(64U * MiB);

    CHECK(pmm_total_frame_count() ==
          (64U * MiB) / PAGE);

    CHECK(pmm_free_frame_count() ==
          (63U * MiB) / PAGE);
}

static void test_empty_allocator(void)
{
    pmm_init(0U);

    CHECK(pmm_total_frame_count() == 0U);
    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);
    CHECK(pmm_alloc_table_frame() == 0U);
}

static void test_memory_cap(void)
{
    pmm_init(UINT32_MAX);

    CHECK(pmm_total_frame_count() ==
          (512U * MiB) / PAGE);

    CHECK(pmm_free_frame_count() ==
          (511U * MiB) / PAGE);
}

static void test_allocation_and_release(void)
{
    pmm_init(64U * MiB);

    uint32_t before = pmm_free_frame_count();

    uint32_t a = pmm_alloc_frame();
    uint32_t b = pmm_alloc_frame();

    CHECK(a >= MiB);
    CHECK(b != 0U);
    CHECK(a != b);
    CHECK((a % PAGE) == 0U);
    CHECK((b % PAGE) == 0U);

    CHECK(pmm_free_frame_count() == before - 2U);

    pmm_free_frame(a);
    pmm_free_frame(b);

    CHECK(pmm_free_frame_count() == before);
}

static void test_double_free(void)
{
    pmm_init(64U * MiB);

    uint32_t before = pmm_free_frame_count();
    uint32_t frame = pmm_alloc_frame();

    CHECK(frame != 0U);

    pmm_free_frame(frame);
    pmm_free_frame(frame);

    CHECK(pmm_free_frame_count() == before);
}

static void test_unaligned_free(void)
{
    pmm_init(64U * MiB);

    uint32_t frame = pmm_alloc_frame();
    uint32_t before = pmm_free_frame_count();

    pmm_free_frame(frame + 1U);

    CHECK(pmm_free_frame_count() == before);

    pmm_free_frame(frame);

    CHECK(pmm_free_frame_count() == before + 1U);
}

static void test_reserved_low_memory(void)
{
    pmm_init(64U * MiB);

    uint32_t before = pmm_free_frame_count();

    pmm_free_frame(0U);
    pmm_free_frame(0x1000U);
    pmm_free_frame(0xB8000U);
    pmm_free_frame(0xFF000U);

    CHECK(pmm_free_frame_count() == before);
    CHECK(pmm_alloc_frame() >= MiB);
}

static void test_out_of_range_free(void)
{
    pmm_init(64U * MiB);

    uint32_t before = pmm_free_frame_count();

    pmm_free_frame(64U * MiB);
    pmm_free_frame(512U * MiB);
    pmm_free_frame(UINT32_MAX);

    CHECK(pmm_free_frame_count() == before);
}


/* =========================================================
 * Allocation constraints
 * ========================================================= */

static void test_alloc_below(void)
{
    pmm_init(64U * MiB);

    uint32_t frame =
        pmm_alloc_frame_below(2U * MiB);

    CHECK(frame >= MiB);
    CHECK(frame + PAGE <= 2U * MiB);

    CHECK(pmm_alloc_frame_below(MiB) == 0U);
}

static void test_alloc_above(void)
{
    pmm_init(64U * MiB);

    uint32_t minimum = 16U * MiB + 1U;

    uint32_t frame =
        pmm_alloc_frame_above(minimum);

    CHECK(frame >= minimum);
    CHECK(frame == 16U * MiB + PAGE);
    CHECK((frame % PAGE) == 0U);

    CHECK(pmm_alloc_frame_above(UINT32_MAX) == 0U);
}

static void test_exhaustion(void)
{
    pmm_init(MiB + 3U * PAGE);

    CHECK(pmm_free_frame_count() == 3U);

    CHECK(pmm_alloc_frame() == MiB);
    CHECK(pmm_alloc_frame() == MiB + PAGE);
    CHECK(pmm_alloc_frame() == MiB + 2U * PAGE);

    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);

    pmm_free_frame(MiB + PAGE);

    CHECK(pmm_free_frame_count() == 1U);
    CHECK(pmm_alloc_frame() == MiB + PAGE);
}


/* =========================================================
 * Page-table frame management
 * ========================================================= */

static void test_table_frame(void)
{
    pmm_init(64U * MiB);

    uint32_t before = pmm_free_frame_count();

    uint32_t frame = pmm_alloc_table_frame();

    CHECK(frame >= MiB);
    CHECK(frame < 12U * MiB);
    CHECK(pmm_is_table_frame(frame) != 0U);

    CHECK(pmm_free_frame_count() == before - 1U);

    pmm_free_table_frame(frame);

    CHECK(pmm_is_table_frame(frame) == 0U);
    CHECK(pmm_free_frame_count() == before);
}

static void test_wrong_free_api(void)
{
    pmm_init(64U * MiB);

    uint32_t ordinary = pmm_alloc_frame();
    uint32_t table = pmm_alloc_table_frame();

    CHECK(ordinary != 0U);
    CHECK(table != 0U);

    uint32_t before = pmm_free_frame_count();

    pmm_free_frame(table);
    pmm_free_table_frame(ordinary);

    CHECK(pmm_free_frame_count() == before);
    CHECK(pmm_is_table_frame(table) != 0U);

    pmm_free_frame(ordinary);
    pmm_free_table_frame(table);

    CHECK(pmm_free_frame_count() == before + 2U);
}

static void test_table_pool_exhaustion(void)
{
    pmm_init(16U * MiB);

    const uint32_t expected = 11U * MiB / PAGE;

    for (uint32_t i = 0U; i < expected; ++i) {
        uint32_t frame = pmm_alloc_table_frame();

        CHECK(frame != 0U);
        CHECK(frame < 12U * MiB);
    }

    CHECK(pmm_alloc_table_frame() == 0U);

    CHECK(pmm_free_frame_count() ==
          4U * MiB / PAGE);

    CHECK(pmm_alloc_frame() >= 12U * MiB);
}


/* =========================================================
 * Multiboot2 memory-map regression tests
 * ========================================================= */

static void test_discontinuous_ram(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, 2U * PAGE, 1U, 0U},
        {32U * MiB, 2U * PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 2U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 4U);

    CHECK(pmm_alloc_frame() == 16U * MiB);
    CHECK(pmm_alloc_frame() == 16U * MiB + PAGE);

    CHECK(pmm_alloc_frame() == 32U * MiB);
    CHECK(pmm_alloc_frame() == 32U * MiB + PAGE);

    CHECK(pmm_alloc_frame() == 0U);
}

static void test_overlapping_reserved_region(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB + PAGE, PAGE, 2U, 0U},
        {16U * MiB, 3U * PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 2U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 2U);

    pmm_free_frame(16U * MiB + PAGE);

    CHECK(pmm_free_frame_count() == 2U);

    CHECK(pmm_alloc_frame() == 16U * MiB);
    CHECK(pmm_alloc_frame() == 16U * MiB + 2U * PAGE);

    CHECK(pmm_alloc_frame() == 0U);
}

static void test_partial_available_frames(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB + 1U, 3U * PAGE - 2U, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 1U);
    CHECK(pmm_alloc_frame() == 16U * MiB + PAGE);
    CHECK(pmm_alloc_frame() == 0U);
}

static void test_partial_reserved_frames(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, 3U * PAGE, 1U, 0U},
        {16U * MiB + PAGE - 1U, 2U, 2U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 2U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 1U);
    CHECK(pmm_alloc_frame() == 16U * MiB + 2U * PAGE);
}

static void test_memory_above_4gib(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {0x100000000ULL + 16U * MiB, PAGE, 1U, 0U},
        {32U * MiB, PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 2U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 1U);
    CHECK(pmm_alloc_frame() == 32U * MiB);
    CHECK(pmm_alloc_frame() == 0U);
}

static void test_uint64_range_overflow(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {UINT64_MAX - 1024U, 4096U, 1U, 0U},
        {32U * MiB, PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 2U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 1U);
    CHECK(pmm_alloc_frame() == 32U * MiB);
}

static void test_kernel_reservation(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, 4U * PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    mb_init(
        16U * MiB + 1U,
        16U * MiB + 2U * PAGE
    );

    CHECK(pmm_free_frame_count() == 2U);

    pmm_free_frame(16U * MiB);

    CHECK(pmm_free_frame_count() == 2U);

    CHECK(pmm_alloc_frame() ==
          16U * MiB + 2U * PAGE);
}

static void test_module_reservation(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, 4U * PAGE, 1U, 0U}
    };

    mb_begin();

    mb_add_module(
        16U * MiB + PAGE,
        16U * MiB + 2U * PAGE
    );

    mb_add_mmap(entries, 1U);
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 3U);

    pmm_free_frame(16U * MiB + PAGE);

    CHECK(pmm_free_frame_count() == 3U);

    CHECK(pmm_alloc_frame() == 16U * MiB);
    CHECK(pmm_alloc_frame() == 16U * MiB + 2U * PAGE);
}

static void test_boot_info_reservation(void)
{
    uintptr_t addr = (uintptr_t)boot_info;

    uint64_t first =
        (uint64_t)addr & ~(uint64_t)(PAGE - 1U);

    const struct multiboot2_mmap_entry entries[] = {
        {first, 2U * PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    mb_init(MiB, MiB + PAGE);

    uint64_t end = (uint64_t)addr + boot_offset;

    uint32_t reserved =
        (uint32_t)((end + PAGE - 1U) / PAGE -
                   first / PAGE);

    CHECK(pmm_free_frame_count() == 2U - reserved);

    uint32_t before = pmm_free_frame_count();

    pmm_free_frame((uint32_t)first);

    CHECK(pmm_free_frame_count() == before);
}

static void test_missing_memory_map(void)
{
    mb_begin();
    mb_finish();

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_total_frame_count() == 0U);
    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);
}

static void test_invalid_entry_size(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    uint32_t invalid_size = 0U;

    memcpy(
        boot_info + 16U,
        &invalid_size,
        sizeof(invalid_size)
    );

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);
}

static void test_invalid_tag_size(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    uint32_t invalid_size = 0U;

    memcpy(
        boot_info + 12U,
        &invalid_size,
        sizeof(invalid_size)
    );

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);
}

static void test_invalid_end_tag(void)
{
    const struct multiboot2_mmap_entry entries[] = {
        {16U * MiB, PAGE, 1U, 0U}
    };

    mb_begin();
    mb_add_mmap(entries, 1U);
    mb_finish();

    uint32_t invalid_type = 99U;

    memcpy(
        boot_info + boot_offset - 8U,
        &invalid_type,
        sizeof(invalid_type)
    );

    mb_init(MiB, 2U * MiB);

    CHECK(pmm_free_frame_count() == 0U);
    CHECK(pmm_alloc_frame() == 0U);
}


/* =========================================================
 * Stress testing
 * ========================================================= */

static void test_repeated_allocation_cycles(void)
{
    pmm_init(64U * MiB);

    uint32_t frames[128];

    uint32_t initial = pmm_free_frame_count();

    for (unsigned cycle = 0U; cycle < 100U; ++cycle) {

        for (unsigned i = 0U; i < 128U; ++i) {

            frames[i] = pmm_alloc_frame();

            CHECK(frames[i] != 0U);
            CHECK((frames[i] % PAGE) == 0U);

            for (unsigned j = 0U; j < i; ++j) {
                CHECK(frames[i] != frames[j]);
            }
        }

        CHECK(pmm_free_frame_count() ==
              initial - 128U);

        for (unsigned i = 128U; i > 0U; --i) {
            pmm_free_frame(frames[i - 1U]);
        }

        CHECK(pmm_free_frame_count() == initial);
    }
}


static void test_user_frame_ownership(void)
{
    pmm_init(32U * MiB);
    const uint32_t initial = pmm_free_frame_count();
    uint32_t frame = pmm_alloc_frame();
    uint32_t table = pmm_alloc_table_frame();
    CHECK(frame != 0U && table != 0U);
    CHECK(pmm_claim_user_frame(0U) != 0);
    CHECK(pmm_claim_user_frame(frame + 1U) != 0);
    CHECK(pmm_claim_user_frame(0x1000U) != 0);
    CHECK(pmm_claim_user_frame(table) != 0);
    CHECK(pmm_claim_user_frame(frame) == 0);
    CHECK(pmm_is_user_frame(frame));
    CHECK(pmm_claim_user_frame(frame) != 0);
    pmm_free_frame(frame);
    pmm_free_table_frame(frame);
    pmm_free_user_frame(table);
    CHECK(pmm_free_frame_count() == initial - 2U);
    CHECK(pmm_is_user_frame(frame));
    CHECK(pmm_is_table_frame(table));
    pmm_free_user_frame(frame);
    CHECK(!pmm_is_user_frame(frame));
    CHECK(pmm_claim_user_frame(frame) != 0);
    pmm_free_user_frame(frame);
    CHECK(pmm_free_frame_count() == initial - 1U);
    pmm_free_table_frame(table);
    CHECK(pmm_free_frame_count() == initial);
    CHECK(irq_enabled == 1U);
}

static void test_user_claim_rollback(void)
{
    pmm_init(32U * MiB);
    uint32_t initial = pmm_free_frame_count();
    uintptr_t prior = irq_guard_enter();
    uint32_t frame = pmm_alloc_frame();
    CHECK(irq_enabled == 0U);
    CHECK(pmm_claim_user_frame(frame) == 0);
    CHECK(irq_enabled == 0U);
    CHECK(pmm_unclaim_user_frame(frame) == 0);
    CHECK(!pmm_is_user_frame(frame));
    CHECK(pmm_unclaim_user_frame(frame) != 0);
    CHECK(pmm_free_frame_count() == initial - 1U);
    pmm_free_user_frame(frame); /* Not owned by userspace after rollback. */
    CHECK(pmm_free_frame_count() == initial - 1U);
    pmm_free_frame(frame);
    CHECK(pmm_free_frame_count() == initial);
    CHECK(irq_enabled == 0U);
    irq_guard_leave(prior);
    CHECK(irq_enabled == 1U);
}

/* =========================================================
 * Test runner
 * ========================================================= */

int main(void)
{
    printf("\n");
    printf("========================================\n");
    printf(" CRUZEIRO KERNEL | PMM UNIT TESTS\n");
    printf("========================================\n\n");

    RUN_TEST(test_initialization);
    RUN_TEST(test_empty_allocator);
    RUN_TEST(test_memory_cap);
    RUN_TEST(test_allocation_and_release);
    RUN_TEST(test_double_free);
    RUN_TEST(test_unaligned_free);
    RUN_TEST(test_reserved_low_memory);
    RUN_TEST(test_out_of_range_free);

    RUN_TEST(test_alloc_below);
    RUN_TEST(test_alloc_above);
    RUN_TEST(test_exhaustion);

    RUN_TEST(test_table_frame);
    RUN_TEST(test_wrong_free_api);
    RUN_TEST(test_table_pool_exhaustion);

    RUN_TEST(test_discontinuous_ram);
    RUN_TEST(test_overlapping_reserved_region);
    RUN_TEST(test_partial_available_frames);
    RUN_TEST(test_partial_reserved_frames);
    RUN_TEST(test_memory_above_4gib);
    RUN_TEST(test_uint64_range_overflow);
    RUN_TEST(test_kernel_reservation);
    RUN_TEST(test_module_reservation);
    RUN_TEST(test_boot_info_reservation);
    RUN_TEST(test_missing_memory_map);
    RUN_TEST(test_invalid_entry_size);
    RUN_TEST(test_invalid_tag_size);
    RUN_TEST(test_invalid_end_tag);

    RUN_TEST(test_repeated_allocation_cycles);
    RUN_TEST(test_user_frame_ownership);
    RUN_TEST(test_user_claim_rollback);

    printf("\n");
    printf("========================================\n");
    printf(" PMM TEST SUMMARY\n");
    printf("========================================\n");
    printf(" Passed     : %u\n", passed);
    printf(" Failed     : %u\n", failed);
    printf(" Assertions : %u\n", assertions);
    printf(" Result     : %s\n",
           failed == 0U ? "SUCCESS" : "FAILURE");
    printf("========================================\n");

    return failed == 0U
        ? EXIT_SUCCESS
        : EXIT_FAILURE;
}

