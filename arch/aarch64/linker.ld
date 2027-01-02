/* SPDX-License-Identifier: Apache-2.0 */
OUTPUT_ARCH(aarch64)
ENTRY(_start)

/* QEMU virt, ELF boot: leave the first 2 MiB of RAM for the DTB. */
MEMORY {
    BOOT (rwx) : ORIGIN = 0x40200000, LENGTH = 2M
}

PHDRS {
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}

SECTIONS {
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } > BOOT :text
    .vectors ALIGN(2048) : {
        KEEP(*(.vectors))
    } > BOOT :text
    .rodata ALIGN(4096) : {
        *(.rodata .rodata.*)
    } > BOOT :rodata
    .data ALIGN(4096) : {
        *(.data .data.*)
    } > BOOT :data
    .bss ALIGN(16) (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } > BOOT :data
    .stack ALIGN(16) (NOLOAD) : {
        __stack_bottom = .;
        . += 16K;
        __stack_top = .;
    } > BOOT :data
    ASSERT(_start == ORIGIN(BOOT), "incorrect AArch64 entry")
    ASSERT((__stack_top & 15) == 0, "misaligned boot stack")
    ASSERT((a64_vectors & 2047) == 0, "misaligned VBAR_EL1")
    ASSERT(SIZEOF(.vectors) == 2048, "incomplete exception table")
    /DISCARD/ : { *(.eh_frame*) *(.comment) }
}
