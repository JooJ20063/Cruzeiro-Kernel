# RV64 supervisor boot and memory discovery on QEMU virt

The goal is one reproducible path from OpenSBI to freestanding C, a
physical memory map, a synchronous exception and a clean shutdown. This is not a full port.

## Build and run

Use the [prerequisites and commands in the README](../README.md#risc-v-boot-and-memory-rv0rv1).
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

1. One hart (ID 0), 128 MiB by default, RAM starting at 0x80000000, OpenSBI in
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
   and memcmp. RV1 parses the DTB before reporting success.
4. A temporary stvec probe executes ebreak. The handler checks scause=3,
   the exact sepc and supervisor origin (SPP). It resumes at a label
   through sret, so the test works with a compressed breakpoint too.
   The probe uses caller-saved registers only and is not a general trap
   handler. Unexpected traps park the hart and fail the test by timeout.
5. After returning to C, the payload reports the RV0 marker, the physical
   map and `RV1: RAM RESERVED USABLE OK`, then requests shutdown via SBI
   SRST. A failure prints `RV0: FAIL` or `RV1: FAIL` with the failed stage.

## RV1: physical memory map, not an allocator

Firmware must supply a readable, 8-byte-aligned DTB above the kernel,
below 4 GiB and entirely inside one 2 MiB placement window on virt. The
physical pointer itself is trusted: without a permanent fault handler
we cannot safely probe arbitrary addresses. RAM size comes from the tree,
not the placement window or a compile-time 128 MiB assumption.

The allocation-free parser accepts FDT v17, big-endian cells, one or two
cells per root address and size, multiple memory banks and multiple
`reg` tuples. It skips disabled nodes. It combines the header reservation
map with static /reserved-memory children (root cell widths, empty ranges),
including reusable areas. This target has no initrd. Dynamic reservations,
translated reserved regions, malformed lengths, overflow, missing RAM
coverage and capacity exhaustion fail boot rather than returning a partial
map. Limits: 32 node levels and 32 intervals per set.

Intervals are physical [start, end). RAM and reservations are individually
sorted and merged. Reserve [0x80000000, 0x80200000) for firmware, the
payload through __stack_top, and exactly the DTB totalsize. Subtract these
byte ranges, then round each remaining interval inward to 4 KiB pages.
Only USABLE counts toward the reported page total. RESERVED can extend
outside RAM. No frames are allocated or written by discovery.

### Validation

- `make ARCH=riscv64 test-riscv64-host`: synthetic trees, mixed cell
  widths, discontiguous and overlapping banks, addresses above 4 GiB,
  unaligned carveouts, bad headers, truncation, depth and range limits.
- `make ARCH=riscv64 test-riscv64-sanitize`: same tests under ASan/UBSan.
- `make -j4 ARCH=riscv64 test`: host suite and serial boots with 64, 128,
  256 and 512 MiB. Each guest must exit successfully within 30 seconds.
  Python independently checks the page set against the requested RAM,
  printed reservations and boot addresses. See `build/riscv64/boot.log`
  (128 MiB) and `boot-<MiB>.log` for other sizes.

## Next boundary

RV2 can allocate from the usable intervals. Do not index the x86 PMM
with an absolute 0x80000000 RAM base. Permanent traps, the timer, Sv39
and userspace remain separate work.

References: [Devicetree specification](https://devicetree-specification.readthedocs.io/en/latest/),
[QEMU virt](https://www.qemu.org/docs/master/system/riscv/virt.html),
[RISC-V firmware handoff](https://docs.kernel.org/arch/riscv/boot.html),
[OpenSBI call IDs](https://github.com/riscv-software-src/opensbi/blob/master/include/sbi/sbi_ecall_interface.h).
