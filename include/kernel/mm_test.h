#pragma once
#include <stdint.h>

/* Destructive pressure of FREE resources only. Idle diagnostic callers
 * must mask interrupts, keep every returned list head and release it.
 * Never use these helpers in allocation or scheduler production paths. */
uint32_t mm_test_hold_free_frames(void);
void mm_test_release_held_frames(uint32_t head);
void *mm_test_hold_free_heap(void);
void mm_test_release_held_heap(void *head);
