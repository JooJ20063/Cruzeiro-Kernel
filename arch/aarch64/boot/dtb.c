/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/boot.h>

/* virt places the FDT at RAM base for an ELF payload, not in x0. */
#define FDT_BASE 0x40000000UL
#define FDT_MAGIC 0xd00dfeedU
#define FDT_V17_HEADER 40U

extern char _start[];

uint32_t a64_dtb_size(void) {
    const uint32_t *header = (const uint32_t *)FDT_BASE;
    uint32_t size = __builtin_bswap32(header[1]);
    if (__builtin_bswap32(header[0]) != FDT_MAGIC ||
        size < FDT_V17_HEADER || size > (uintptr_t)_start - FDT_BASE)
        return 0;
    return size;
}
