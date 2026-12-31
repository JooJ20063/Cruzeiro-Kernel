# RV64 supervisor boot and physical memory on QEMU virt

The goal is one reproducible path from OpenSBI to freestanding C, a
physical memory map, a frame allocator, a synchronous exception and a clean
shutdown. This is not a full port.

## Build and run

Use the [prerequisites and commands in the README](../README.md#risc-v-boot-and-memory-rv0rv1rv2).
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
   map and `RV1: RAM RESERVED USABLE OK`. It exercises RV2 before requesting
   shutdown via SBI SRST. A failure prints the stage and a reason.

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

## RV2: single-frame physical allocator

`arch/riscv64/mm/pmm.c` takes the validated RV1 map. The descriptors live
in kernel BSS. A packed bitmap covers the logical concatenation of usable
pages, not the physical address space between banks. Reserve one 4 KiB
bitmap page per 32,768 RV1 pages (round up) at the start of the first
usable range that fits. This deliberately sizes the bitmap before removing
its own frames. The original map stays immutable:

    PMM total = RV1 usable pages - bitmap pages

Initialization fails if the ranges are malformed, overlap reservations,
do not fit in RAM, cannot hold the bitmap or leave no allocatable frame.
Physical RAM reported by OpenSBI must be accessible in S-mode. Only the
boot adapter casts the bitmap address to a pointer; the host test uses
local storage instead. These assumptions do not define a future Sv39 map.

- Call `rv_pmm_init` on zero-initialized state; never reset a live pool.
- `rv_pmm_alloc` returns one physical address or zero on exhaustion. Frames
  are **not cleared**. A future userspace mapper must clear them before use.
- `rv_pmm_free` returns zero on success, -1 for unaligned, non-pool or
  already-free pages. It does not track process ownership or references.
- Use on one hart with interrupts masked. No locks or heap are required.

The diagnostic payload performs two complete cycles **on every boot**.
It probes both ends of boundary frames, reports contiguous runs of actual
allocations as `ALLOC1` and `ALLOC2`, tests OOM and invalid frees, retries
with exactly one frame available, and returns the entire pool. Both
`RV2: restored=` counts must equal `RV2: free=`. The final marker is
`RV2: ALLOC RW OOM INVALID REUSE RELEASE OK`. Full-pool tests belong to
this diagnostic stage, not the normal path of a future multitasking kernel.

## Validation

- `make ARCH=riscv64 test-riscv64-host`: synthetic trees, mixed cell
  widths, discontiguous and overlapping banks, addresses above 4 GiB,
  unaligned carveouts, bad headers, truncation, depth and range limits.
  For the PMM, compare against known fixture addresses over two cycles,
  including holes, the last frame of a bank and a multi-page bitmap that
  must skip a small first bank.
- `make ARCH=riscv64 test-riscv64-sanitize`: same tests under ASan/UBSan.
- `make -j4 ARCH=riscv64 test`: host suite and serial boots with 64, 128,
  256 and 512 MiB. Each guest must exit successfully within 30 seconds.
  Python independently checks the page set against the requested RAM,
  printed reservations and boot addresses, computes the bitmap reservation
  and compares each allocation set (including uniqueness) with the remaining
  frames. Counts vary with the linked payload and DTB. See `build/riscv64/boot.log`
  (128 MiB) and `boot-<MiB>.log` for other sizes.

## Next boundary

Permanent traps, the timer, Sv39 and userspace remain separate work.
Do not infer direct-map permissions from PMM eligibility.

References: [Devicetree specification](https://devicetree-specification.readthedocs.io/en/latest/),
[QEMU virt](https://www.qemu.org/docs/master/system/riscv/virt.html),
[RISC-V firmware handoff](https://docs.kernel.org/arch/riscv/boot.html),
[OpenSBI call IDs](https://github.com/riscv-software-src/opensbi/blob/master/include/sbi/sbi_ecall_interface.h).
