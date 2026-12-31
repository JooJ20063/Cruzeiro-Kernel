/* SPDX-License-Identifier: Apache-2.0 */
.section .text.entry, "ax"
.balign 4
.global _start
.type _start, @function
_start:
    /* OpenSBI: a0 = hart ID, a1 = physical DTB. One boot stack for RV0. */
    csrci sstatus, 2
    csrw sie, zero
    la t0, .Lpark
    csrw stvec, t0
    bnez a0, .Lpark
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la sp, __stack_top

    /* Poison a witness so a zero-filled ELF loader cannot mask missing BSS init. */
    la t0, rv_bss_witness
    li t1, -1
    sd t1, 0(t0)
    la t0, __bss_start
    la t1, __bss_end
.Lclear:
    bgeu t0, t1, .Lenter
    sd zero, 0(t0)
    addi t0, t0, 8
    j .Lclear
.Lenter:
    mv a2, sp
    call rv_boot
.balign 4
.Lpark:
    wfi
    j .Lpark
.size _start, . - _start

/* Boot-only synchronous probe. No stack switch, IRQs or other callers.
 * Only the expected supervisor breakpoint may return through sret. */
.section .text, "ax"
.balign 4
.global rv_probe_trap
.type rv_probe_trap, @function
rv_probe_trap:
    la t0, .Ltrap
    csrrw t1, stvec, t0
    li a0, 0
.Lbreak:
    ebreak
.Lresume:
    csrw stvec, t1
    ret
.balign 4
.Ltrap:
    csrr t0, scause
    li t2, 3
    bne t0, t2, .Lunexpected
    csrr t0, sepc
    la t2, .Lbreak
    bne t0, t2, .Lunexpected
    csrr t0, sstatus
    andi t0, t0, 0x100   /* SPP: previous mode was supervisor. */
    beqz t0, .Lunexpected
    la t0, .Lresume
    csrw sepc, t0
    li a0, 1
    sret
.Lunexpected:
    csrw stvec, t1
    jr t1
.size rv_probe_trap, . - rv_probe_trap
