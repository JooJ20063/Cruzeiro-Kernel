/*
 * Host fault-injection tests for the actual kmalloc implementation.
 * PMM, VMM and IRQ services are simulated; guest VMM batch mapping is
 * exercised separately by the Ring 0 vmmtrans diagnostic.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <kernel/kmalloc.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/irq_guard.h>
#include <kernel/panic.h>
#include <kernel/klog.h>
#include <kernel/ramfs.h>
#include <kernel/mm_account.h>

#define TEST_HEAP_START 0x00C00000U
#define TEST_HEAP_END   0x01000000U
#define TEST_PAGE       4096U
#define TEST_CAPACITY   (TEST_HEAP_END - TEST_HEAP_START)
#define TEST_PAGES      (TEST_CAPACITY / TEST_PAGE)
#define TEST_FRAME_BASE 0x02000000U

static unsigned assertions, passed;
#define CHECK(expr) do { ++assertions; if (!(expr)) { \
    fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    exit(EXIT_FAILURE); } } while (0)

static uint8_t allocated[TEST_PAGES];
static uint32_t mappings[TEST_PAGES];
static uint32_t free_frames, alloc_calls, map_calls, fail_alloc_at;
static uint8_t fail_mapping, irq_enabled;

void kernel_panic(const char *reason, const registers_t *regs)
{
    (void)regs;
    fprintf(stderr, "unexpected kernel panic: %s\n", reason);
    exit(EXIT_FAILURE);
}

void klog_warn(const char *msg) { (void)msg; }

uintptr_t irq_guard_enter(void)
{
    uintptr_t previous = irq_enabled;
    irq_enabled = 0U;
    return previous;
}

void irq_guard_leave(uintptr_t state)
{
    CHECK(irq_enabled == 0U);
    irq_enabled = (uint8_t)(state != 0U);
}

uint32_t pmm_alloc_frame(void)
{
    CHECK(!irq_enabled);
    ++alloc_calls;
    if (fail_alloc_at != 0U && alloc_calls == fail_alloc_at) {
        return 0U;
    }
    for (uint32_t i = 0U; i < TEST_PAGES; ++i) {
        if (!allocated[i]) {
            allocated[i] = 1U;
            --free_frames;
            return TEST_FRAME_BASE + i * TEST_PAGE;
        }
    }
    return 0U;
}

void pmm_free_frame(uint32_t frame)
{
    CHECK(!irq_enabled);
    CHECK(frame >= TEST_FRAME_BASE);
    CHECK((frame - TEST_FRAME_BASE) % TEST_PAGE == 0U);
    const uint32_t idx = (frame - TEST_FRAME_BASE) / TEST_PAGE;
    CHECK(idx < TEST_PAGES);
    CHECK(allocated[idx] != 0U);
    allocated[idx] = 0U;
    ++free_frames;
}

uint32_t pmm_free_frame_count(void) { return free_frames; }
uint8_t pmm_is_table_frame(uint32_t frame) { (void)frame; return 0U; }

int vmm_map_pages(uintptr_t va, const uint32_t *frames,
                  uint32_t count, uint32_t flags)
{
    CHECK(!irq_enabled);
    ++map_calls;
    CHECK(flags == VMM_PAGE_RW);
    CHECK(va >= TEST_HEAP_START && va < TEST_HEAP_END);
    CHECK((va - TEST_HEAP_START) % TEST_PAGE == 0U);
    uint32_t idx = (uint32_t)((va - TEST_HEAP_START) / TEST_PAGE);
    CHECK(count != 0U && count <= TEST_PAGES - idx);

    for (uint32_t i = 0U; i < count; ++i) {
        CHECK(frames[i] >= TEST_FRAME_BASE);
        CHECK((frames[i] - TEST_FRAME_BASE) % TEST_PAGE == 0U);
        uint32_t f = (frames[i] - TEST_FRAME_BASE) / TEST_PAGE;
        CHECK(f < TEST_PAGES && allocated[f]);
    }

    /* A VMM transaction either updates every mapping or none. */
    if (fail_mapping) return -1;
    for (uint32_t i = 0U; i < count; ++i) {
        mappings[idx + i] = frames[i];
    }
    return 0;
}

static uint8_t saved_heap[TEST_CAPACITY];
static uint8_t saved_frames[TEST_PAGES];
static uint32_t saved_maps[TEST_PAGES];
static uint32_t saved_free, saved_mapped, saved_blocks, saved_used, saved_unused;

static void reset_fixture(void)
{
    memset((void *)(uintptr_t)TEST_HEAP_START, 0x5A, TEST_CAPACITY);
    memset(allocated, 0, sizeof(allocated));
    for (uint32_t i = 0U; i < TEST_PAGES; ++i) {
        mappings[i] = TEST_HEAP_START + i * TEST_PAGE; /* identity mapping */
    }
    free_frames = TEST_PAGES;
    alloc_calls = map_calls = fail_alloc_at = 0U;
    fail_mapping = 0U;
    irq_enabled = 1U;
    kmalloc_init();
    CHECK(kheap_check());
}

static void snapshot(void)
{
    saved_free = free_frames;
    saved_mapped = kmalloc_bytes_mapped();
    saved_blocks = kmalloc_block_count();
    saved_used = kmalloc_bytes_used();
    saved_unused = kmalloc_bytes_free();
    memcpy(saved_frames, allocated, sizeof(allocated));
    memcpy(saved_maps, mappings, sizeof(mappings));
    memcpy(saved_heap, (void *)(uintptr_t)TEST_HEAP_START, TEST_CAPACITY);
}

static void unchanged(void)
{
    CHECK(kheap_check());
    CHECK(irq_enabled != 0U);
    CHECK(free_frames == saved_free);
    CHECK(kmalloc_bytes_mapped() == saved_mapped);
    CHECK(kmalloc_block_count() == saved_blocks);
    CHECK(kmalloc_bytes_used() == saved_used);
    CHECK(kmalloc_bytes_free() == saved_unused);
    CHECK(memcmp(saved_frames, allocated, sizeof(allocated)) == 0);
    CHECK(memcmp(saved_maps, mappings, sizeof(mappings)) == 0);
    CHECK(memcmp(saved_heap, (void *)(uintptr_t)TEST_HEAP_START, TEST_CAPACITY) == 0);
}

static void test_success_range(void)
{
    void *ptr = kmalloc(2U * TEST_PAGE);
    CHECK(ptr != NULL && ((uintptr_t)ptr & 15U) == 0U);
    CHECK(kmalloc_bytes_mapped() == 3U * TEST_PAGE);
    CHECK(free_frames == TEST_PAGES - 3U);
    CHECK(map_calls == 1U);
    CHECK(mappings[0] == TEST_FRAME_BASE);
    CHECK(mappings[1] == TEST_FRAME_BASE + TEST_PAGE);
    CHECK(mappings[2] == TEST_FRAME_BASE + 2U * TEST_PAGE);
    CHECK(mappings[3] == TEST_HEAP_START + 3U * TEST_PAGE);
    kfree(ptr);
    CHECK(kheap_check() && irq_enabled);
}

static void test_first_frame_oom(void)
{
    snapshot();
    fail_alloc_at = 1U;
    CHECK(kmalloc(TEST_PAGE) == NULL);
    CHECK(map_calls == 0U);
    unchanged();
}

static void test_partial_frame_oom(void)
{
    snapshot();
    fail_alloc_at = 3U;
    CHECK(kmalloc(2U * TEST_PAGE) == NULL);
    CHECK(alloc_calls == 3U && map_calls == 0U);
    unchanged();
    fail_alloc_at = 0U;
    CHECK(kmalloc(2U * TEST_PAGE) != NULL);
    CHECK(kheap_check());
}

static void test_mapping_failure(void)
{
    snapshot();
    fail_mapping = 1U;
    CHECK(kmalloc(2U * TEST_PAGE) == NULL);
    CHECK(alloc_calls == 3U && map_calls == 1U);
    unchanged();
    fail_mapping = 0U;
    CHECK(kmalloc(2U * TEST_PAGE) != NULL);
}

static void test_existing_payload_oom(void)
{
    uint8_t *ptr = kmalloc(64U);
    CHECK(ptr != NULL);
    memset(ptr, 0xAB, 64U);
    snapshot();
    fail_alloc_at = alloc_calls + 2U;
    CHECK(kmalloc(2U * TEST_PAGE) == NULL);
    unchanged();
    for (uint32_t i = 0U; i < 64U; ++i) CHECK(ptr[i] == 0xAB);
}

static void test_realloc_oom(void)
{
    uint8_t *ptr = kmalloc(64U);
    void *neighbor = kmalloc(64U);
    CHECK(ptr != NULL && neighbor != NULL);
    memset(ptr, 0x81, 64U);
    snapshot();
    fail_mapping = 1U;
    CHECK(krealloc(ptr, 3U * TEST_PAGE) == NULL);
    unchanged();
    fail_mapping = 0U;
    uint8_t *next = krealloc(ptr, 3U * TEST_PAGE);
    CHECK(next != NULL);
    for (uint32_t i = 0U; i < 64U; ++i) CHECK(next[i] == 0x81);
    kfree(neighbor);
    kfree(next);
    CHECK(kheap_check());
}

static void test_free_tail_oom(void)
{
    void *ptr = kmalloc(64U);
    CHECK(ptr != NULL);
    kfree(ptr);
    snapshot();
    fail_alloc_at = alloc_calls + 2U;
    CHECK(kmalloc(3U * TEST_PAGE) == NULL);
    unchanged();
    fail_alloc_at = 0U;
    CHECK(kmalloc(3U * TEST_PAGE) != NULL);
    CHECK(kheap_check());
}

static void test_limits(void)
{
    snapshot();
    CHECK(kmalloc(0U) == NULL);
    CHECK(kmalloc(UINT32_MAX) == NULL);
    CHECK(kmalloc(TEST_CAPACITY) == NULL);
    unchanged();
    void *ptr = kmalloc(TEST_CAPACITY - 64U);
    CHECK(ptr != NULL);
    CHECK(kmalloc_bytes_mapped() == TEST_CAPACITY);
    CHECK(free_frames == 0U);
    snapshot();
    CHECK(kmalloc(TEST_PAGE) == NULL);
    unchanged();
    kfree(ptr);
    CHECK(kheap_check());
}

static void test_shrink_coalesce(void)
{
    void *a = kmalloc(1024U);
    void *b = kmalloc(1024U);
    CHECK(a != NULL && b != NULL);
    CHECK(((uintptr_t)a & 15U) == 0U && ((uintptr_t)b & 15U) == 0U);
    memset(a, 0x37, 64U);
    CHECK(krealloc(a, 64U) == a);
    CHECK(kheap_check());
    for (uint32_t i = 0U; i < 64U; ++i) CHECK(((uint8_t *)a)[i] == 0x37);
    kfree(b);
    kfree(a);
    CHECK(kheap_check());
    CHECK(kmalloc_block_count() == 1U);
}

static void test_nested_irq_state(void)
{
    irq_enabled = 0U;
    void *ptr = kmalloc(128U);
    CHECK(ptr != NULL && irq_enabled == 0U);
    CHECK(kheap_check() && irq_enabled == 0U);
    ptr = krealloc(ptr, 2U * TEST_PAGE);
    CHECK(ptr != NULL && irq_enabled == 0U);
    kfree(ptr);
    CHECK(kheap_check() && irq_enabled == 0U);
    irq_enabled = 1U;
}

/* Exercise the real RAMFS/VFS against the real heap. The persistent test
 * file must be counted as live until explicit removal, not silently forgiven
 * as an allocator leak. Repeat with the original baseline. */
static void test_ring3_fixture_accounting(void)
{
    const uint8_t payload[] = "CZK userspace file I/O works\n";
    CHECK(init_ramfs(0U, 0U) == NULL);
    mm_account_t base = { free_frames, kmalloc_bytes_mapped(), kmalloc_bytes_used() };
    CHECK(vfs_resolve("/ring3.txt") == NULL);
    for (unsigned i = 0U; i < 3U; ++i) {
        fs_node_t *node = vfs_create("/ring3.txt", FS_FILE | FS_WRITABLE);
        CHECK(node != NULL);
        CHECK(write_fs(node, 0U, sizeof(payload)-1U, payload) == sizeof(payload)-1U);
        uint8_t readback[sizeof(payload)-1U];
        CHECK(read_fs(node, 0U, sizeof(readback), readback) == sizeof(readback));
        CHECK(memcmp(readback, payload, sizeof(readback)) == 0);
        mm_account_t live = { free_frames, kmalloc_bytes_mapped(), kmalloc_bytes_used() };
        CHECK(mm_account_compare(base, live, TEST_PAGE) == MM_ACCOUNT_HEAP_DELTA);
        CHECK(vfs_create("/ring3.txt", FS_FILE | FS_WRITABLE) == node);
        CHECK(kmalloc_bytes_used() == live.used_bytes);
        CHECK(vfs_remove("/ring3.txt") == 0);
        CHECK(vfs_resolve("/ring3.txt") == NULL);
        mm_account_t after = { free_frames, kmalloc_bytes_mapped(), kmalloc_bytes_used() };
        CHECK(mm_account_compare(base, after, TEST_PAGE) == MM_ACCOUNT_OK);
        CHECK(kheap_check());
    }
}

static void run(const char *name, void (*test)(void))
{
    reset_fixture();
    printf("[TEST] %s\n", name);
    test();
    CHECK(kheap_check());
    ++passed;
    puts("       PASS");
}

#define RUN(fn) run(#fn, fn)

int main(void)
{
    void *p = mmap((void *)(uintptr_t)TEST_HEAP_START, TEST_CAPACITY,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) {
        perror("mmap heap model");
        return EXIT_FAILURE;
    }

    RUN(test_success_range);
    RUN(test_first_frame_oom);
    RUN(test_partial_frame_oom);
    RUN(test_mapping_failure);
    RUN(test_existing_payload_oom);
    RUN(test_realloc_oom);
    RUN(test_free_tail_oom);
    RUN(test_limits);
    RUN(test_shrink_coalesce);
    RUN(test_nested_irq_state);
    RUN(test_ring3_fixture_accounting);

    CHECK(munmap(p, TEST_CAPACITY) == 0);
    printf("HEAP TEST SUMMARY: Passed=%u Failed=0 Assertions=%u\n",
           passed, assertions);
    return EXIT_SUCCESS;
}

