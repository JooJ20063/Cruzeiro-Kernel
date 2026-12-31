# A0: AArch64 on QEMU virt

This target checks the handoff from an ELF entry point to freestanding C
and back from a synchronous exception. It is not a phone boot image.
There is no RAM discovery, allocator, MMU setup, IRQ service, scheduler
or shell yet. The kernel version and libk memory routines are shared;
the board and exception code live under `arch/aarch64/`.

## Build

See the [commands in the README](../README.md#aarch64-boot-a0).
The defaults are `CROSS_COMPILE=aarch64-linux-gnu-` and
`QEMU_AARCH64=qemu-system-aarch64`. GNU as reads plain `.s` files.
The compiler uses general registers only; the ELF links without libc.
If APT proposes removing the x86 multilib toolchain, keep it and use
a separate build environment for the cross compiler, as in CI.

Use `make ARCH=aarch64 ARM_RAM=256M run-serial` to override 128 MiB,
`V=1` to see commands, and `make ARCH=aarch64 clean` to remove only
`build/aarch64/`. Run and test use TCG with one Cortex-A53, no secure
world and no virtualization extensions.

## Boot contract

1. [QEMU virt ELF boot](https://www.qemu.org/docs/master/system/arm/virt.html#hardware-configuration-information-for-bare-metal-programming)
   places the DTB at RAM base, 0x40000000. Unlike the Linux image protocol,
   this path does not take a DTB pointer from x0. The linker places
   `_start` at 0x40200000. A0 checks the big-endian magic and total size
   against the space before the ELF, not the structure of the full tree.
2. `boot/boot.s` masks DAIF, requires EL1, selects SP_EL1, sets a 16 KiB
   stack and installs VBAR_EL1. It poisons a BSS witness and clears the BSS
   in 16-byte chunks. The linker checks the entry, stack and vector layout.
3. `boot/main.c` checks the handoff, DTB header and shared libk routines.
   `arch/aarch64/boot/console.c` formats text and hexadecimal values.
   `arch/aarch64/platform/virt.c` selects the first UART at 0x09000000.
   `drivers/console/pl011.c` polls the transmit FIFO and writes one byte
   using the supplied MMIO base. The base and the PSCI HVC conduit are
   properties of this QEMU board, not AArch64 requirements.
4. `trap/vectors.s` provides 16 slots at 128-byte intervals. Only the EL1h
   synchronous slot can resume, and only for BRK #0xa0 at the expected PC.
   It advances ELR_EL1 by four bytes and returns with ERET. This is a
   bounded probe, not a general context switch. Unexpected exceptions
   report ESR_EL1, ELR_EL1 and FAR_EL1; FAR is only meaningful for faults
   that define it. The fatal path assumes a working stack and UART.
5. `boot/power.c` requests PSCI SYSTEM_OFF. Returning to the host after
   the success marker is intentional. A successful QEMU exit alone is
   not a successful boot.

## Regression

`make ARCH=aarch64 test` includes a host test of the PL011 driver with two
independent simulated register windows (`make ARCH=aarch64 test-pl011`).
The QEMU suite boots the normal ELF with 64, 128, 256 and
512 MiB of RAM. A separate ELF replaces only the probe with BRK #0xa1.
The latter must print the unexpected-exception diagnostic with syndrome
0xF20000A1 instead of the success marker. Each run has a timeout and
disconnected stdin. See `build/aarch64/boot-*.log` and `unexpected.log`.
