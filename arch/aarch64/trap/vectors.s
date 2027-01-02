/* SPDX-License-Identifier: Apache-2.0 */
// Four groups of four 128-byte slots. Only sync from EL1h can resume.
.section .vectors, "ax"
.balign 2048
.global a64_vectors
a64_vectors:
.macro slot target
    b \target
    .balign 128
.endm
.rept 4
    slot .Lfatal
.endr
    slot .Lsync
.rept 11
    slot .Lfatal
.endr

.text
.Lsync:
    // A0 handles exactly one probe. Preserve all registers it touches.
    stp x0, x1, [sp, #-16]!
    mrs x0, esr_el1
    ldr w1, =0xf20000a0         // BRK64, IL=1, immediate 0xa0
    cmp w0, w1
    b.ne .Lfatal
    mrs x0, elr_el1
    adr x1, a64_probe_pc
    cmp x0, x1
    b.ne .Lfatal
    add x0, x0, #4
    msr elr_el1, x0
    ldr x0, =a64_trap_seen
    mov x1, #1
    str x1, [x0]
    ldp x0, x1, [sp], #16
    eret

.Lfatal:
    mrs x0, esr_el1
    mrs x1, elr_el1
    mrs x2, far_el1
    b a64_fatal
