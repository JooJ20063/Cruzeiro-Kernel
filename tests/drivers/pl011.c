/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <driver/console/pl011.h>

int main(void) {
    /* Two independent MMIO windows. FR at +0x18: TXFE set, TXFF clear. */
    volatile uint32_t a[7] = { [6] = 0x80 };
    volatile uint32_t b[7] = { [6] = 0x80 };

    pl011_putc((uintptr_t)a, 0xff);
    assert(a[0] == 0xff && b[0] == 0);
    pl011_putc((uintptr_t)b, 'B');
    assert(a[0] == 0xff && b[0] == 'B');
    pl011_putc((uintptr_t)a, 0);
    assert(a[0] == 0 && b[0] == 'B');
    assert(a[6] == 0x80 && b[6] == 0x80);
    return 0;
}
