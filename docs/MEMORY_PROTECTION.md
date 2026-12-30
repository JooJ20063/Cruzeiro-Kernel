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
Ring 0 code. ELF startup stacks and kernel stacks have separate guard
mechanisms, described below. Do not deliberately overflow a running Ring 0
stack without a dedicated emergency exception stack.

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

## Kernel stack guards (M4.3)

The x86 backend reserves 128 two-page slots starting at `0xFF802000`,
immediately after the two temporary physical mapping pages. Each live slot
has an absent 4 KiB guard followed by a supervisor RW 4 KiB stack. The
temporary window's PDE is pinned in every address space, including when all
its PTEs are absent. Generic mapping APIs still reject the entire reserved PDE;
only the dedicated stack allocator may install/remove stack PTEs.

- Allocation zeroes one ordinary physical frame, publishes its supervisor
  mapping in all registered roots, and records the frame only on success.
  No physical frame is allocated for the guard.
- New address spaces inherit the supervisor mappings; neither clones nor
  their teardown own the stack frames. The scheduler owns stack lifetime.
- Cleanup rejects an invalid, vacant, guard or currently executing stack.
  Removal precedes TLB invalidation and physical release; the IRQ guard
  serializes updates on the current UP target.
- The scheduler uses this allocator instead of kmalloc, including rollback,
  zombie collection and orphan reaping. The stack remains mapped across
  execve CR3 changes. Idle restores the bootstrap stack top in the TSS.
- The bootstrap stack remains 16 KiB; a page-aligned physical page reserved
  within the kernel image immediately below it is unmapped during protection
  setup and checked in inherited roots. This boot guard costs one reserved
  image frame; it is not a PMM allocation.

Acceptance:
- On a clean idle shell: `pmm`, `kstacktest`, `vmmprot`, `elfguard`,
  `elfoom`, `pmm`. Expect
  `kstacktest: SHARED GUARD CAPACITY OOM REUSE RELEASE OK` and unchanged
  free-frame count. The diagnostic fills all 128 slots, tests physical OOM
  with vacant slots, proves public mapping APIs cannot modify the stack
  area, and tests real reads across CR3 changes and zeroed reuse.
  The ELF OOM test also exercises scheduler stack PMM failure when a
  TCB-sized heap block is already mapped.
- Run `ring3as`, `ring3test`, `elfrun /bin/execprobe`,
  `elfrun /bin/stackprobe`; collect all completed tasks with `waittest`.
  Confirm `vmm spaces=0`, `pmm`, `kheap`, `kheapcheck`; repeat to
  distinguish heap growth from a leak. `ps` shows live task stacks in the
  guarded high virtual region, rather than the heap.
- Separate boots: `pfault stack` writes into a reserved live test slot's
  guard while executing on an intact bootstrap stack; `pfault bootstack`
  writes to the bootstrap guard. Both must report #PF code 0x2 with
  `KERNEL STACK GUARD PAGE` classification. Exit QEMU (Ctrl+A, X) after
  each fatal test.

A genuine stack overflow may leave insufficient space to enter the #PF
handler on i386. A dedicated double-fault task/exception stack remains
required for reliable reporting of that condition, rather than a possible
triple fault. These tests access guards from a healthy kernel stack and
do not claim recovery from an actual Ring 0 overflow. A jump that skips the
guard is also not detected by a single absent page.

## Timer Hardening

### Protection Against Divide-By-Zero in PIT Configuration
To ensure that the PIT (Programmable Interval Timer) operates safely in both 32-bit and 64-bit modes, we implement checks to prevent divide-by-zero errors during configuration. This is crucial for stability and reliability in timer operations, especially when dealing with various system states.

### Safe Timer IRQ Implementation
A robust implementation of timer IRQ handling is established, focusing on preventing unwanted system states and ensuring that the interrupts are processed correctly without causing system crashes or unpredictable behavior.

### Hardening Measures in IRQ0 Handler
The IRQ0 handler, responsible for timer interrupts, has been fortified with additional checks and balances to handle edge cases effectively. This includes verifying the integrity of timer states before processing interrupts, thereby reducing the risk of faults that can lead to system instability.
## M5.1: fatal double-fault path and accounting

On IA-32 the #DF vector uses a DPL0 task gate (selector 0x30),
not an interrupt gate. A second available 32-bit TSS has its own
8 KiB static, page-aligned supervisor stack and the permanent kernel
page-directory root. Its root is initialized before CR0.PG; the
normal TSS at 0x28 continues to serve Ring 3 transitions and software
scheduling. Startup asserts the gate, descriptor, root and emergency
stack mappings. The CPU saves the interrupted context into the normal
TSS; the fatal handler runs on the emergency stack, reports the prior
EIP/ESP and CR2, and halts. It does not allocate, return, or attempt
to recover a corrupt kernel. A failure of the emergency path itself
can still cause a triple fault.

### Frame accounting

`mmaccount begin` and `mmaccount end` capture quiescent snapshots
under IRQ masking: no private spaces, only idle, no live shell heap
slots, structurally valid heap. Compare:

    PMM_free_before + heap_mapped_before / PAGE_SIZE
    == PMM_free_after + heap_mapped_after / PAGE_SIZE

Also require identical heap used bytes. Heap growth may stay mapped
after free by design; this is not, on its own, a leak. The monitor
reports mismatches rather than panicking, and keeps the baseline for
repeat cycles. This is a conservation check for controlled workloads,
not proof against every leak or compensating ownership error.

### QEMU acceptance

1. Clean boot, `dftest` => `GATE TSS ROOT STACK OK`.
2. `mmaccount begin`; run `kstacktest`, `vmmprot`, `elfguard`,
   `elfoom`; `mmaccount end` => `FRAMES HEAP USED OK`.
3. Run `ring3as`, `ring3test`, `elfrun /bin/execprobe`,
   `elfrun /bin/stackprobe`; collect all five zombies with
   `waittest`. Check `ps`, `vmm`, run `ring3clean`, then `mmaccount end`, `kheapcheck`.
   Repeat the workload without resetting the accounting baseline.
   Any unexpected frame or used-byte delta requires investigation.
4. Separate boots for destructive tests: `pfault overflow` and
   `pfault bootoverflow` move ESP to a stack bottom and perform a
   push into the absent guard. Delivery of the page fault itself
   faults on the exhausted stack, requiring the #DF task gate.
   Expect `*** DOUBLE FAULT ***`, `EMERGENCY STACK: OK`,
   error 0, old ESP at the corresponding stack bottom and CR2 in
   its guard, then the fatal halt (no return to shell). Reboot between
   tests. Existing `pfault stack` and `pfault bootstack` still
   trigger ordinary #PF from a healthy stack.

### M5.1 follow-up: persistent RAMFS test fixture

The QEMU log for 2055785 showed that after reaping five tasks the
PMM differential (-2 frames) matched retained heap growth (+8192 B)
but heap used remained +464 B. Both real overflow tests entered
the independent TSS and halted successfully. The Ring 3 file I/O
test creates /ring3.txt: the x86 RAMFS entry is 200 bytes (208 B
after allocator alignment) and its initial data buffer is 256 B,
matching the observed 464 B. The file persists intentionally after
its process closes it, so process reaping must not delete it.

Run `ring3clean` after all child tasks are collected. It removes
only the fixture created by the current monitor's Ring 3 test,
requires idle/no private spaces, checks no idle descriptor refers
to the file, and checks the exact expected contents. A preexisting
file prevents test launch; an unexpected file is never deleted.
`mmaccount` remains strict and retains the original baseline.
Three repetitions of actual RAMFS create/write/read/remove using
the production heap and simulated PMM/VMM are covered by the host
suite. QEMU should report `ring3clean: FIXTURE RELEASE OK bytes=464`
and `mmaccount: FRAMES HEAP USED OK` after cleanup; repeat without
resetting the baseline to detect accumulated losses.

## M5.2: repeatable x86 memory regression

Run from the repository root on Linux with the ISO toolchain, Python 3
(standard library only) and qemu-system-i386:

```sh
make test-mm-qemu
# Optional longer run with the same baseline:
make test-mm-qemu MM_CYCLES=5
```

This builds the normal ISO. The runner uses TCG, 128 MiB, one virtual
CPU, serial stdio, no network or host disks, and a fresh VM for each
fatal probe. It terminates only the processes it launched. No interactive
QEMU session is required. Serial logs under build/mm-qemu/ are replaced
on the next run. The default timeout is 60 seconds per expected marker;
for a slow host, after building the ISO use
`python3 tests/mm/qemu_serial.py --timeout 120`.

1. Check boot flags and 11 shell diagnostics including real OOM,
   high frames, TLB invalidation and guarded stacks. Require an unchanged
   PMM/heap snapshot.
2. Run the five-child workload at least twice in one boot. Do not
   insert sleeps between commands: the shell prompt can precede async
   task output. Wait for completion markers and verify the actual PIDs,
   PID 0 parentage, zombie status and exit codes before and during reap.
   Confirm zero private spaces, heap integrity, release of the RAMFS
   fixture, and independently recompute frame conservation. The only
   expected `FAIL HEAP_USED_DELTA` is the deliberate pre-cleanup
   measurement with 464 bytes still live. Require a stable post-cleanup
   snapshot across cycles, without baking in a build-specific PMM count.
3. Check real Ring 3 protection and null faults, TTY foreground input
   and return to the shell, and verify no residual allocation.
4. Boot twice more, one overflow per VM. Check emergency TSS markers,
   guard addresses, error zero, and no immediate guest exit/reboot.
   A halt marker is not a claim of recovery or a test of every #DF.

A failure exits nonzero with the stage and log path. This complements
the host suites; it is not run by the default build or by make check.
The fast serial workload exposed a parentage bug: executing a command
during IRQ4 could make the second address-space probe (PID 2) the
parent of ring3test. Deferring command dispatch to idle keeps process
ownership and memory cleanup independent of input timing.

## M5.3: memory checks in freestanding-build

On push and pull_request, the existing x86 build job now runs these
commands after the freestanding and Multiboot2 checks:

```sh
make -C tests/mm test
UBSAN_OPTIONS=halt_on_error=1 make -C tests/mm sanitize
make test-mm-qemu
```

The last target builds the ISO once and runs the two-cycle regression
and both fatal boots using software emulation. It has a five-minute CI
limit. A missing marker, timeout, or failed check fails the job. On a
QEMU failure, inspect the log tails in the next step; reproduce locally
to get complete serial logs. Host sanitizers instrument the host tests,
not the freestanding kernel. No KVM or interactive terminal is required.
