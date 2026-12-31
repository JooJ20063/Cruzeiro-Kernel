# RV0: RV64 supervisor boot on QEMU virt

The goal is one reproducible path from OpenSBI to freestanding C, a
synchronous exception and a clean shutdown. This is not a full port.

## Build and run

Use the [prerequisites and commands in the README](../README.md#risc-v-first-boot-rv0).
The compiler prefix defaults to `CROSS_COMPILE=riscv64-unknown-elf-` and
the emulator to `QEMU_RISCV64=qemu-system-riscv64`. If QEMU cannot find
its firmware, set `RISCV_BIOS` to an RV64 OpenSBI generic `fw_dynamic.bin`.
The target uses RV64IMAC plus Zicsr, LP64 soft-float and the medany code
model. `make ARCH=riscv64 size` reports section sizes; `V=1` shows commands.

Everything goes under `build/riscv64/`: `czk_riscv64.elf`, the link map,
objects, dependencies and the automated test's `boot.log`.
`make ARCH=riscv64 clean` removes this directory only. The default
`make clean` removes the entire shared build directory.

## Boot contract

1. One hart (ID 0), 128 MiB of RAM starting at 0x80000000, OpenSBI in
   M-mode, address translation off. The linker reserves a 2 MiB window
   starting at 0x80200000 for the payload, away from the firmware.
   Separate ELF segments describe permissions; there is no page protection yet.
2. `_start` masks supervisor interrupts, preserves a0 (hart ID) and a1
   (DTB address), sets gp and a 16 KiB stack aligned to 16 bytes, and
   clears BSS. A deliberately nonzero witness makes this check meaningful
   even when the ELF loader has already zeroed memory.
3. C prints the handoff over the virt UART at 0x10000000, checks the
   initial stack, BSS and DTB envelope (alignment, address range, magic,
   total size), then exercises libk memset, memcpy, overlapping memmove
   and memcmp. No device tree nodes are interpreted yet.
4. A temporary stvec probe executes ebreak. The handler checks scause=3,
   the exact sepc and supervisor origin (SPP). It resumes at a label
   through sret, so the test works with a compressed breakpoint too.
   The probe uses caller-saved registers only and is not a general trap
   handler. Unexpected traps park the hart and fail the test by timeout.
5. Only after returning to C does the payload print the success marker
   and request shutdown via SBI SRST. A failed boot check prints
   `RV0: FAIL <stage>` instead. The automated test requires both the
   marker and a successful emulator exit; a timeout is never a pass.

## Next boundary

Before enabling a physical allocator, parse the FDT memory banks and
reserved regions. Exclude firmware, the ELF including its stack, and
the DTB. Do not index the x86 PMM with an absolute 0x80000000 RAM base.
A permanent trap frame, timer, Sv39 and userspace are later milestones.

References: [QEMU virt](https://www.qemu.org/docs/master/system/riscv/virt.html),
[RISC-V firmware handoff](https://docs.kernel.org/arch/riscv/boot.html),
[OpenSBI call IDs](https://github.com/riscv-software-src/opensbi/blob/master/include/sbi/sbi_ecall_interface.h).
