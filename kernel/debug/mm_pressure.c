#include <kernel/mm_test.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/assert.h>
#include <kernel/kmalloc.h>

/*
 * Exhaust actual PMM capacity without heap or a giant stack array.
 * Free ordinary frames hold a temporary singly-linked list in their first
 * word. Ascending allocation avoids repeatedly scanning the exhausted prefix.
 * Only the idle diagnostic may do this, with interrupts masked.
 */
uint32_t mm_test_hold_free_frames(void)
{
    uint32_t head = 0U;
    uint32_t next_min = VMM_PAGE_SIZE;
    uint32_t frame;
    while ((frame = pmm_alloc_frame_above(next_min)) != 0U) {
        KASSERT(frame >= next_min);
        int result = vmm_copy_to_phys(frame, &head, sizeof(head));
        KASSERT(result == 0);
        head = frame;
        next_min = frame + VMM_PAGE_SIZE;
    }
    KASSERT(pmm_free_frame_count() == 0U);
    return head;
}

void mm_test_release_held_frames(uint32_t head)
{
    while (head != 0U) {
        uint32_t next = 0U;
        int result = vmm_copy_from_phys(&next, head, sizeof(next));
        KASSERT(result == 0);
        KASSERT(next == 0U || next < head);
        pmm_free_frame(head);
        head = next;
    }
}

/* Consume all usable free heap blocks while PMM is already exhausted.
 * The linked list uses test-owned payloads, not extra allocator metadata. */
void *mm_test_hold_free_heap(void)
{
    void *head = 0;
    KASSERT(pmm_free_frame_count() == 0U);
    for (;;) {
        uint32_t amount = kmalloc_bytes_free();
        void *block = 0;
        while (amount >= 16U) {
            block = kmalloc(amount);
            if (block != 0) break;
            amount /= 2U;
        }
        if (block == 0) {
            block = kmalloc(16U);
            if (block == 0) return head;
        }
        *(void **)block = head;
        head = block;
    }
}

void mm_test_release_held_heap(void *head)
{
    while (head != 0) {
        void *next = *(void **)head;
        kfree(head);
        head = next;
    }
}
