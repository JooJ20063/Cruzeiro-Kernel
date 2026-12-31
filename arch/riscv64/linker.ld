/* SPDX-License-Identifier: Apache-2.0 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

/* The first 2 MiB belong to firmware. Restrict RV0 to the next 2 MiB. */
MEMORY {
    BOOT (rwx) : ORIGIN = 0x80200000, LENGTH = 2M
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
    .rodata ALIGN(4096) : {
        *(.rodata .rodata.* .srodata .srodata.*)
    } > BOOT :rodata
    .data ALIGN(4096) : {
        *(.data .data.*)
        __global_pointer$ = . + 0x800;
        *(.sdata .sdata.*)
    } > BOOT :data
    .bss ALIGN(8) (NOLOAD) : {
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > BOOT :data
    .stack ALIGN(16) (NOLOAD) : {
        __stack_bottom = .;
        . += 16K;
        __stack_top = .;
    } > BOOT :data
    ASSERT(_start == ORIGIN(BOOT), "incorrect OpenSBI entry")
    ASSERT((__stack_top & 15) == 0, "misaligned boot stack")
    /DISCARD/ : { *(.eh_frame*) *(.comment) }
}
