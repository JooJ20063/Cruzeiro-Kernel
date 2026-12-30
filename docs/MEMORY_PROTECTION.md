# Memory Protection

CZK_x86 uses 32-bit non-PAE paging with 4 KiB pages. CR0.WP is mandatory.
There is no NX bit in this configuration: read-only is not non-executable.

## Bootstrap protections

PMM reserves the loaded image and boot data. Initial identity mappings skip
page zero. Allocation failure while building the identity map or the two-slot
physical access window is fatal, before using an incomplete map.
The mapping API rejects virtual page zero even if the physical frame is valid.

The linker aligns each section group to a distinct page boundary.
`arch/x86/mm/protection.c` applies and checks the effective PDE and PTE
permissions for **every** linked page before the heap and userspace start.

| Region | Kernel root | Fresh private root |
| --- | --- | --- |
| Null page | Absent | Absent |
| .text, .rodata (including unwind metadata) | Supervisor RO | Supervisor RO |
| .data, .bss (including GOT) | Supervisor RW | Supervisor RW |
| .usertext template | User RO | Supervisor RO |
| .userdata template | User RW | Supervisor RW |

Linked Ring 3 diagnostic tasks receive private copies of their template
pages; arbitrary ELF tasks inherit only supervisor mappings. The kernel root
is not a userspace execution context. The template's USER flag authorizes
the legacy clone routine, not sharing those pages with Ring 3 processes.

Privileged physical copy operations and explicit supervisor map operations
remain trusted mechanisms. These checks are not a defense against arbitrary
Ring 0 code. The current kernel stack does not have a dedicated unmapped guard
page; the older `pfault stack` recursion is not a safe guard-page test.
The ELF startup stack has its own guard, described below.

## QEMU acceptance (M4.1)

1. In the idle shell with no remaining user spaces: `pmm`, `vmmprot`, `pmm`.
   Expect `vmmprot: WP NULL TEXT RODATA DATA BORROWED OK` and unchanged
   free-frame count. The test allocates, switches to and destroys a fresh root.
2. Run `ring3prot` (three independent processes) and `ring3fault` (null).
   Confirm each printed PID faults with the expected hardware error code:

   | Process | Access | #PF error |
   | --- | --- | --- |
   | prot-kread | Read supervisor data | 0x5 |
   | prot-kwrite | Write supervisor data | 0x7 |
   | prot-utext | Write private user code | 0x7 |
   | ring3-fault | Write page zero | 0x6 |

   Reap all four via `waittest`: code -14 (displayed as 4294967282 by
   the current unsigned formatter), never 99. The shell must remain alive.
   Run `vmm`, `vmmprot`, `kheapcheck`; spaces must return to zero.
   Repeat to detect incremental frame loss; heap growth can retain pages
   after the first round.
3. Run `ring3test`, `ring3as`, `elfrun /bin/execprobe` and existing
   memory diagnostics. Reap all children before checking final frame count.
4. **Separate boots, fatal tests:** `pfault text`, `pfault readonly`,
   and `pfault null`. Expect a genuine CPU #PF with error 0x3 for each
   read-only write and 0x2 for the null write. An unexpected successful
   access triggers an explicit kernel panic instead. Exit QEMU
   (Ctrl+A, X in serial mode) and reboot between these tests.

## ELF stack guard (M4.2)

The stack still contains four 4 KiB user-writable pages, or 16 KiB:
`[0xFF7FC000, 0xFF800000)`. The page immediately below them,
`[0xFF7FB000, 0xFF7FC000)`, is reserved by the ELF loader and must
remain absent. The guard consumes no data frame. The PT_LOAD byte range,
rounded up to pages, must end at or before the guard's start.
Both inspection and actual loading enforce the same rule. A conflict
returns `ELF32_ERR_STACK_CONFLICT` before publishing an address space
or process; `execve` returns its existing ENOEXEC mapping without
replacing the running image.

Stack setup separately preflights all five pages to reject existing mappings,
even if a conflict occurs at the last stack page. OOM midway through
stack setup still rolls back through destruction of the unpublished image.

Acceptance in QEMU:
- `pmm`, `elfguard`, `elfoom`, `pmm`: expect
  `elfguard: BOUNDARY COLLISION STACK GUARD RELEASE OK`,
  unchanged PMM count and the existing ELF OOM success. The synthetic
  fixture checks five overlapping ranges, an adjacent legal segment,
  a mapping injected into the guard, and a mapping injected into the
  final stack page. It verifies correct permissions, cleanup and
  unchanged PID output on rejected spawn.
- `elfrun /bin/stackprobe`: real Ring 3 write/read to the lowest mapped
  stack page and a write to ELF data must succeed; expect
  `stackprobe: bottom RW OK; touching guard` and #PF at
  `0xFF7FBFFC` with error 0x6.
- `waittest` must return -14 (unsigned display 4294967282), not 99.
  `vmm`, `pmm`, `kheapcheck`, then repeat to confirm no incremental leaks.
- Regressions: `elfrun /bin/execprobe`, `ring3as`, `ring3test`;
  collect completed children.

A single guard page detects contiguous stack growth into it, not arbitrary
jumps over the guard. The legacy linked Ring 3 template stack and Ring 0
stacks are separate mechanisms; this milestone does not claim guard
coverage for those. A future user heap/mmap API must respect the same
reservation.

## Timer Hardening

### Protection Against Divide-By-Zero in PIT Configuration
To ensure that the PIT (Programmable Interval Timer) operates safely in both 32-bit and 64-bit modes, we implement checks to prevent divide-by-zero errors during configuration. This is crucial for stability and reliability in timer operations, especially when dealing with various system states.

### Safe Timer IRQ Implementation
A robust implementation of timer IRQ handling is established, focusing on preventing unwanted system states and ensuring that the interrupts are processed correctly without causing system crashes or unpredictable behavior.

### Hardening Measures in IRQ0 Handler
The IRQ0 handler, responsible for timer interrupts, has been fortified with additional checks and balances to handle edge cases effectively. This includes verifying the integrity of timer states before processing interrupts, thereby reducing the risk of faults that can lead to system instability.