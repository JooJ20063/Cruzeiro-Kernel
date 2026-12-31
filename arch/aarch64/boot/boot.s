/* SPDX-License-Identifier: Apache-2.0 */
.section .text.entry, "ax"
.global _start
.type _start, %function
_start:
    msr daifset, #0xf
    mrs x0, CurrentEL
    cmp x0, #4                  // EL1 only, no firmware or EL2 transition
    b.ne .Lpark
    msr SPSel, #1
    ldr x0, =__stack_top
    mov sp, x0
    ldr x0, =a64_vectors
    msr vbar_el1, x0
    isb

    // Ensure a zero-filling ELF loader cannot mask a missing BSS clear.
    ldr x0, =a64_bss_witness
    mov x1, #-1
    str x1, [x0]
    ldr x0, =__bss_start
    ldr x1, =__bss_end
.Lclear:
    cmp x0, x1
    b.hs .Lenter
    stp xzr, xzr, [x0], #16
    b .Lclear
.Lenter:
    mov x0, sp
    bl a64_boot
.Lpark:
    wfi
    b .Lpark
.size _start, . - _start
