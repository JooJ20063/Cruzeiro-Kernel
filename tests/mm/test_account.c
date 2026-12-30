#include <assert.h>
#include <stdio.h>
#include <kernel/mm_account.h>

int main(void)
{
    mm_account_t base = {32388U, 36864U, 33056U};
    mm_account_t retained = {32386U, 45056U, 33056U};
    assert(mm_account_compare(base, base, 4096U) == MM_ACCOUNT_OK);
    assert(mm_account_compare(base, retained, 4096U) == MM_ACCOUNT_OK);
    assert(mm_account_compare(retained, base, 4096U) == MM_ACCOUNT_OK);
    retained.free_frames--;
    assert(mm_account_compare(base, retained, 4096U) == MM_ACCOUNT_FRAME_DELTA);
    retained.free_frames += 2U;
    assert(mm_account_compare(base, retained, 4096U) == MM_ACCOUNT_FRAME_DELTA);
    retained.free_frames--;
    retained.used_bytes++;
    assert(mm_account_compare(base, retained, 4096U) == MM_ACCOUNT_HEAP_DELTA);
    retained.free_frames--;
    assert(mm_account_compare(base, retained, 4096U) ==
           (MM_ACCOUNT_FRAME_DELTA | MM_ACCOUNT_HEAP_DELTA));
    retained.mapped_bytes++;
    assert(mm_account_compare(base, retained, 4096U) == MM_ACCOUNT_BAD_GEOMETRY);
    assert(mm_account_compare(base, base, 0U) == MM_ACCOUNT_BAD_GEOMETRY);
    mm_account_t large = {UINT32_MAX, 4096U, 0U};
    mm_account_t small = {0U, 0U, 0U};
    assert(mm_account_compare(large, small, 4096U) == MM_ACCOUNT_FRAME_DELTA);
    puts("10 mm_account checks passed");
    return 0;
}
