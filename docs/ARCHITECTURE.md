# Cruzeiro Kernel Architecture

This document describes the current architecture of the **Cruzeiro Kernel (CZK)**, its main implemented subsystems, and how they interact.

Primary development currently takes place on **CZK_x86**, the 32-bit implementation for the x86 architecture.

The **CZK_x86-64** path exists in an experimental state and does not yet have the same level of maturity as CZK_x86.

The boot sequence and hardware descriptions below refer to CZK_x86 unless stated otherwise. For new ports and drivers, follow the [cross-port review rules](#381-cross-port-review-rules).

---

## 1. Overview

Cruzeiro Kernel is the kernel of the **Cruzeiro OS** project.

The project is developed mainly in **C and Assembly**, using its own kernel architecture and its own system call ABI.

The long-term goal is not to reproduce the internal architecture of Linux, but to build an independent system while adopting POSIX-like interfaces where they are useful for portability and software development.

CZK_x86 currently includes support for:

- boot through GRUB and Multiboot2;
- execution on physical x86 hardware through Legacy/CSM;
- GDT;
- IDT;
- ISR and IRQ infrastructure;
- PIC;
- PIT;
- PS/2 keyboard;
- VGA text mode;
- PMM;
- VMM;
- paging;
- kernel page protection;
- dynamic kernel heap;
- VFS;
- RAMFS;
- preemptive scheduler;
- separate process and task abstractions;
- process-owned PID, parent PID, address-space handle and FD table;
- task lifecycle management;
- sleep and wait queues;
- lazy FPU context management;
- TSS;
- system call interface through `int 0x80`;
- safe userspace memory access through uaccess helpers;
- Ring 3 fault isolation for recoverable CPU exceptions;
- basic userspace file I/O through VFS/RAMFS;
- Ring 0 diagnostic shell.

**Ring 3** execution is functional for the current linked regression programs. Private per-process address spaces are functional; external ELF userspace is the next major execution milestone.

---

## 2. Boot Sequence

CZK_x86 uses **GRUB** as its bootloader and follows the **Multiboot2** protocol.

The basic initialization flow is:

```text
Firmware
   ↓
GRUB
   ↓
Multiboot2
   ↓
arch/x86/boot/boot.s
   ↓
GDT
   ↓
initial stack
   ↓
kernel_main()
   ↓
subsystem initialization
```

### 2.1 Initial Entry Point

The file:

```text
arch/x86/boot/boot.s
```

contains `_start`, which represents the initial execution point of the kernel.

The main sequence is:

1. interrupts are initially disabled using `cli`;
2. the kernel GDT is loaded with `lgdt`;
3. the data segment selectors are reloaded;
4. `CS` is reloaded through a far jump;
5. an initial kernel stack is configured;
6. the Multiboot2 information pointer received in `EBX` is passed to `kernel_main`;
7. main execution continues in C.

If `kernel_main()` unexpectedly returns, the bootstrap enters a `hlt` loop.

---

## 3. Multiboot2

CZK_x86 uses a Multiboot2 header so that GRUB can recognize the kernel.

The header contains the magic number:

```text
0xE85250D6
```

along with the remaining fields required by the Multiboot2 specification.

After loading the kernel, GRUB provides the bootstrap with information about the boot environment, including the address of the Multiboot2 information structure.

This structure is later used by the kernel to obtain information such as the physical memory map.

---

## 4. Global Descriptor Table — GDT

The GDT defines the segments and privilege levels used by the x86 architecture.

CZK_x86 currently uses selectors for:

```text
0x08 — Kernel Code
0x10 — Kernel Data
0x18 — User Code
0x20 — User Data
0x28 — TSS
```

The effective selectors for Ring 3 execution use RPL 3:

```text
User CS = 0x1B
User DS = 0x23
```

The GDT is loaded during bootstrap before entering `kernel_main`.

The user code and user data segments already prepare the system for future CPL3 execution.

---

## 5. Task State Segment — TSS

CZK_x86 includes a **Task State Segment** implementation to support privilege transitions.

The TSS currently uses:

```text
Selector: 0x28
Kernel SS: 0x10
```

The task register (`TR`) is loaded using:

```asm
ltr
```

and its initialization has already been validated during kernel testing.

The `esp0` field will be used to indicate which kernel stack the CPU must use when performing a transition:

```text
Ring 3
   ↓
Ring 0
```

This mechanism will be essential for:

- interrupts originating from userspace;
- exceptions originating from userspace;
- system calls;
- preemption of Ring 3 processes.

---

## 6. Interrupt Descriptor Table — IDT

The IDT defines the gates used by the CPU for:

- exceptions;
- hardware interrupts;
- software interrupts.

CZK installs:

```text
0–31     CPU Exceptions
32–47    Hardware IRQs
128      System Call Gate
129      Scheduler Yield Gate
```

Most gates use Ring 0 privilege.

The `0x80` entry uses DPL 3 so that Ring 3 code can invoke system calls.

The internal scheduler yield vector remains restricted to the kernel.

---

## 7. ISR and IRQ

Low-level stubs are implemented in Assembly.

Main files:

```text
boot/isr.s
boot/irq.s
```

The stubs perform:

1. CPU context preservation;
2. interrupt frame normalization;
3. call into the C handler;
4. state restoration;
5. return through `iret`.

The saved context layout is represented by `registers_t`.

This structure contains:

```text
GS
FS
ES
DS

EDI
ESI
EBP
ESP
EBX
EDX
ECX
EAX

Interrupt Number
Error Code

EIP
CS
EFLAGS
User ESP
User SS
```

The frame format allows the scheduler to use the interrupt context itself to perform context switches.

---

## 8. PIC — Programmable Interrupt Controller

CZK currently uses the legacy **8259 PIC**.

During boot, the PICs are remapped to:

```text
Master PIC → 0x20
Slave PIC  → 0x28
```

to avoid conflicts with CPU exception vectors.

All IRQs are initially masked, and only the required devices are enabled.

The main IRQs currently in use are:

```text
IRQ0 — PIT
IRQ1 — PS/2 keyboard
```

The kernel also sends the appropriate EOI commands after interrupt processing.

---

## 9. PIT — Programmable Interval Timer

The **8253/8254 PIT** currently provides the main timer source for CZK_x86.

The timer operates at approximately:

```text
100 Hz
```

Each IRQ0:

- increments the kernel tick counter;
- updates timing state;
- participates in the sleep mechanism;
- may trigger preemption;
- allows the scheduler to select another task.

The PIT is therefore the temporal foundation of the current preemptive scheduler.

---

## 10. PS/2 Keyboard

The keyboard uses IRQ1.

The input flow is:

```text
Keyboard
   ↓
PS/2 Controller
   ↓
IRQ1
   ↓
kernel handler
   ↓
scancode read
   ↓
translation
   ↓
shell
```

The current implementation includes basic ABNT2 keyboard translation, including modifiers such as:

- Shift;
- Caps Lock.

The shell currently runs directly in Ring 0.

---

## 11. VGA Text Mode

The current console uses VGA text mode.

The video memory address is:

```text
0xB8000
```

The driver implements:

- character output;
- colors;
- cursor control;
- screen clearing;
- scrolling.

This path currently works both in QEMU and on physical hardware through Legacy/CSM boot.

In the future, the system is expected to gain framebuffer support for modern environments without relying on VGA text mode.

---

## 12. Physical Memory Manager — PMM

The PMM manages physical frames of:

```text
4 KiB
```

Allocation state is tracked through a bitmap.

During initialization:

1. the kernel receives the Multiboot2 information pointer;
2. it searches for the memory map tag;
3. it walks the reported memory regions;
4. regions marked as available are released for allocation;
5. sensitive regions are reserved again.

Reserved regions include:

```text
0 – 1 MiB
kernel image
Multiboot2 structure
```

The PMM currently manages physical memory up to:

```text
512 MiB
```

A future expansion is expected to allow a much larger portion of the 32-bit physical address space to be managed.

---

## 13. Virtual Memory Manager — VMM

The VMM manages:

- page directory;
- page tables;
- mapping;
- unmapping;
- protection flags.

CZK_x86 currently uses:

```text
4 KiB pages
```

Available flags include:

```text
Present
Read/Write
User
```

The kernel initially uses identity mapping for the regions required during bootstrap.

A supervisor-only temporary mapping window is reserved at `0xFF800000` (PDE 1022). Two 4 KiB slots let the kernel temporarily map arbitrary physical frames for physical-to-virtual access, physical copies and zeroing. This allows user pages to live anywhere managed by the PMM instead of being restricted to the low bootstrap identity map. PDE 1023 remains free for a future recursive-paging design.

Page-directory and page-table frames are still allocated below 12 MiB so the current kernel can manipulate paging structures directly through the bootstrap identity mapping.

Virtual page zero remains unmapped as protection against null pointer dereferences.

### x86 paging, TLB and VMM boundary (M3.1–M3.3)

- `arch/x86/mm/paging.c` and `arch/x86/include/arch/x86/paging.h`: non-PAE page-table geometry, CR3 load/read, paging and write-protect enablement, CR2 fault address.
- `arch/x86/mm/tlb.c` and `arch/x86/include/arch/x86/tlb.h`: local CPU page/range invalidation after final PDE/PTE publication. Loading a different CR3 discards the previous non-global translations.
- `arch/x86/mm/vmm.c`: address-space lifecycle, mapping transactions, permission policy and frame ownership. The public API in `include/kernel/vmm.h` exposes an opaque `vmm_space_t` handle. Only the backend encodes or decodes hardware roots (CR3 on x86). Consumers never cast a handle to a physical address.

- `arch/x86/include/arch/mm_layout.h`: build-selected layout for PMM, VMM, heap and uaccess (4 KiB pages, 512 MiB physical address ceiling, low-memory reservation, direct-access table pool, bootstrap window, heap and user VA bounds). The x86 addresses are unchanged. The generic PMM still indexes absolute physical frame numbers and parses Multiboot2; nonzero-base DRAM and other boot protocols remain separate porting work.

The generic handle supports absence (`VMM_SPACE_NONE`), equality, and backend operations. It is not a numeric root or a pointer to memory consumers may dereference. Current backend handles are not generation-tagged, so retired handles must not be retained or used after destruction. The VMM address-space interface is now separated from x86 root semantics; physical addresses, bootstrap parsing, scheduler register frames and ELF/uapi details still require explicit work for RISC-V.

The current x86 VMM is serialized with nested local IRQ guards. No SMP shootdown, PCID, PAE, or x86-64 implementation is implied. `vmmtlb` exercises actual volatile accesses after batch replacement, last-PTE removal/recreation and switches between private address spaces; it also checks frame recovery.

---

## 14. Memory Protection

After paging initialization, the kernel protects code and read-only data regions.

The sections:

```text
.text
.rodata
```

are mapped without write permission.

The:

```text
CR0.WP
```

bit also remains enabled.

This means that even code executing in Ring 0 must respect write permissions on protected pages.

Invalid writes can therefore be detected through page faults.

---

## 15. Page Fault Handler

The exception:

```text
#PF — Vector 14
```

has dedicated handling.

The kernel reads:

```text
CR2
```

to identify the address that triggered the fault.

The error code is used to classify situations such as:

- non-present page;
- write to read-only page;
- user access;
- reserved bit violation;
- instruction fetch fault;
- null pointer access;
- possible stack overflow.

CPU state is displayed before the kernel enters a halt state.

---

## 16. Kernel Heap

The kernel heap provides dynamic allocation through:

```c
kmalloc()
```

The subsystem includes testing and integrity checking mechanisms.

The shell provides commands to:

- test allocations;
- check for corruption;
- inspect heap state.

The heap is used by several CZK subsystems, including tasks and internal kernel structures.

---

## 17. Processes and Tasks

CZK now separates the **process** abstraction from the schedulable **task** abstraction.

A `process_t` owns process-wide resources:

- PID and parent PID;
- process name;
- exit status;
- opaque address-space handle (`address_space`, type `vmm_space_t`);
- file descriptor table.

A `task_t` owns execution and scheduler state:

- TID;
- pointer to its owning process;
- scheduler state;
- saved CPU context;
- wake tick and block reason;
- kernel stack;
- FPU state;
- wait queue linkage.

The current process model is deliberately **1 process : 1 task**. This preserves the already-tested scheduler and Ring 3 behavior while establishing the ownership boundary needed for future multiple threads per process.

Current task states include:

```text
RUNNING
READY
BLOCKED
ZOMBIE
```

Tasks may block for sleep or event waits. Process resources remain associated with the process until its final task is reaped.

---

## 18. Scheduler

CZK_x86 currently uses a preemptive scheduler.

Task selection is based on round-robin scheduling.

The scheduler directly interacts with the interrupt frame received through the timer.

During a context switch, the kernel may return from the IRQ using the execution context of another task.

The system currently supports:

- preemption;
- yield;
- sleep;
- wakeup;
- blocking;
- task exit;
- zombie tasks;
- reaper.

A dedicated software interrupt is used for yield:

```text
int 0x81
```

This vector remains internal to the kernel.

---

## 19. Sleep

Tasks may request temporary suspension based on kernel ticks.

A sleeping task follows the transition:

```text
RUNNING
   ↓
BLOCKED
   ↓
timer advances
   ↓
wake_tick reached
   ↓
READY
```

This avoids busy waiting and allows other tasks to use the CPU while the sleeping task waits.

---

## 20. Wait Queues

CZK includes wait queues for event-based synchronization.

The main operations include:

```text
task_wait()
task_wake()
wake_one()
wake_all()
```

The implementation uses a dedicated queue of waiters.

The mechanism was designed to avoid lost wakeups by correctly managing interrupt state.

Wait queues are expected to become useful for:

- blocking I/O;
- pipes;
- sockets;
- processes;
- drivers;
- IPC.

---

## 21. Process and Task Lifecycle

In process model v1, one task represents the execution context of one process.

When userspace exits or a recoverable Ring 3 exception terminates execution:

```text
RUNNING task
   ↓
process exit status recorded
   ↓
process FD table closed
   ↓
task becomes ZOMBIE
   ↓
wait/reaper
   ↓
task resources + process object released
```

Task-owned resources include the kernel stack and FPU storage. Process-owned resources include the FD table and the future address-space resources.

`wait()` operates on child process PIDs and retrieves the process exit status, even though the scheduler currently maintains the corresponding zombie through its single task.

---

## 22. FPU and Lazy Context Switching

CZK includes FPU/SSE support using a lazy context switching mechanism.

Instead of saving and restoring the FPU state on every context switch, the kernel uses:

```text
CR0.TS
```

When a task attempts to use the FPU without owning the currently active FPU context, the CPU raises:

```text
#NM — Device Not Available
```

The `#NM` handler identifies the current FPU state owner and performs the required context transition.

This reduces unnecessary FPU context operations.

---

## 23. System Calls

CZK exposes its current userspace ABI through:

```text
int 0x80
```

The ABI uses:

```text
EAX — syscall number / return value
EBX — arg1
ECX — arg2
EDX — arg3
```

Failures use negative public error numbers from `uapi/include/czk/errno.h`.

The current ABI contains 13 calls:

```text
write
exit
getpid
yield
getppid
sleep
wait
open
read
close
lseek
fstat
readdir
```

Pointer arguments are validated through the uaccess layer rather than dereferenced directly by syscall handlers. File operations use the FD table owned by the current process.

---

## 24. VFS

The Virtual File System provides a common abstraction for file operations.

The current interface includes conceptually POSIX-like operations such as:

```text
open
close
read
write
readdir
```

The goal is to allow different filesystems to use the same access layer.

This API belongs to Cruzeiro OS and does not attempt to reproduce the internal Linux ABI.

---

## 25. RAMFS

RAMFS is currently the filesystem available during kernel execution.

It supports:

- file creation;
- reading;
- writing;
- directory listing.

Shell commands use the VFS layer to access RAMFS.

RAMFS is expected to remain useful even after persistent filesystems are introduced.

---

## 26. Kernel Shell

CZK currently includes an internal shell used mainly for:

- debugging;
- testing;
- inspection;
- subsystem validation.

The shell currently executes in Ring 0.

Available functionality includes tests related to:

- timer;
- scheduler;
- tasks;
- PMM;
- VMM;
- heap;
- filesystem;
- panic;
- system calls;
- TSS.

The normal user interface is expected to move to Ring 3 in the future.

The kernel shell may remain available as a privileged diagnostic tool.

---

## 27. Logging

The internal logging system uses:

```text
klog
```

to record important kernel events and state transitions.

Logs are particularly useful during:

- boot;
- subsystem initialization;
- diagnostics;
- testing.

---

## 28. Kernel Panic

Fatal failures use a centralized panic routine.

The panic system can display:

- reason;
- registers;
- interrupt vector;
- error code.

After the dump, the kernel disables interrupts and enters a halt state.

The shell also includes mechanisms to deliberately trigger controlled exceptions during testing.

---

## 29. Bare-Metal Execution

CZK_x86 has already been validated on physical x86 hardware.

The boot path used:

```text
GRUB
Multiboot2
Legacy/CSM
```

During bare-metal testing, the following components were successfully validated:

- boot;
- VGA;
- keyboard;
- PIT;
- PIC;
- scheduler;
- context switching;
- wait queues;
- sleep;
- heap;
- TSS;
- `int 0x80`.

Native UEFI boot is not yet supported.

---

## 30. Ring 3

The current linked Ring 3 regression environment is operational.

Validated capabilities include:

- CPL3/CPL0 transitions through the TSS;
- user code, data and stack mappings;
- preemption while executing Ring 3 code;
- system calls through `int 0x80`;
- `copy_from_user()`, `copy_to_user()` and bounded userspace string copies;
- rejection of kernel-only pointers supplied by userspace;
- typed syscall errors;
- per-process standard file descriptors;
- RAMFS file create/open/read/write/close;
- `lseek`, `fstat` and `readdir`;
- recoverable Ring 3 page faults, invalid opcodes and general-protection faults terminating only the offending task/process.

Ring 0 faults remain kernel-fatal.

The major remaining step is to stop linking test userspace into the kernel image and instead populate these private process address spaces from external ELF executables.

---

## 31. Process Model v1

The first process/task separation is implemented.

Current ownership is:

```text
process_t
├── PID / PPID
├── name and exit status
├── opaque address-space handle (`vmm_space_t`)
└── FD table

task_t
├── TID
├── process_t *
├── CPU context
├── kernel stack
├── scheduler state
└── FPU state
```

Every process still has exactly one task, but user processes now receive a private page directory and private page-table copies.

Kernel mappings remain supervisor-only and reference the same physical kernel frames in every address space. The linked Ring 3 `.usertext` and `.userdata` sections are copied into private physical frames for each user process, so two processes may use the same virtual addresses without sharing writable userspace state.

The scheduler switches the opaque address-space handle together with the task context; the x86 backend loads CR3. A private address space may have only one owning process in the current model, including while a process is a zombie. Kernel heap mappings are synchronized into all live address spaces so privilege transitions and kernel stacks remain valid across a context switch.

Process model v1 keeps paging-structure frames below 12 MiB so page directories and page tables remain directly reachable through the bootstrap identity mapping. User pages no longer have that restriction: the temporary mapping window can access and populate arbitrary physical frames managed by the PMM.

---

## 32. ELF Loader

An ELF loader is planned to allow external program loading.

The future execution flow is expected to be approximately:

```text
filesystem
   ↓
ELF file
   ↓
ELF parser
   ↓
segment mapping
   ↓
process stack
   ↓
entry point
   ↓
Ring 3
```

This will allow applications to be compiled specifically for the Cruzeiro OS ABI.

---

## 33. Future Userspace

Cruzeiro OS is expected to provide its own userspace components.

Planned projects include:

```text
CLibC
Cruzeiro C Library

CPKG
Cruzeiro Package Manager
```

The goal is to provide POSIX-like APIs where useful while remaining independent from the Linux ABI and Linux internal architecture.

---

## 34. Persistent Storage

After processes and userspace are established, support for physical storage will be required.

The future roadmap includes:

```text
storage driver
   ↓
block layer
   ↓
persistent filesystem
   ↓
mounting
   ↓
program loading
```

ATA/AHCI drivers are possible candidates for the first implementations.

---

## 35. Future Hardware Support

Other planned subsystems include:

- PCI enumeration;
- ACPI;
- APIC;
- USB;
- framebuffer;
- storage devices;
- network drivers;
- SMP.

These components will be implemented progressively as the core infrastructure matures.

---

## 36. Networking — Long-Term Goal

A custom networking stack is a long-term objective.

A possible progression is:

```text
NIC driver
   ↓
Ethernet
   ↓
ARP
   ↓
IPv4
   ↓
ICMP
   ↓
UDP
   ↓
TCP
   ↓
sockets
```

---

## 37. Architectures

### CZK_x86

Current primary implementation.

Characteristics:

```text
32-bit
protected mode
paging
Multiboot2
GRUB
Legacy/CSM bare metal
```

### CZK_x86-64

Experimental implementation.

The 64-bit path does not yet have feature parity with CZK_x86 and will be developed progressively.

### CZK_riscv64

[RV0–RV2](RISCV64.md) boot on QEMU `virt` with OpenSBI, discover RAM and reservations from the device tree, and exercise a physical frame allocator.

### CZK_aarch64

[A0](AARCH64.md) boots an ELF at EL1 on QEMU `virt`, checks the DTB header, writes to a PL011 console and tests synchronous exception return. This is a board-specific test target, not a claim of support for physical devices.

---

## 38. Architectural Philosophy

Cruzeiro Kernel is not intended to be a reimplementation of Linux.

The current philosophy can be summarized as:

```text
POSIX-like source interfaces
+
independent ABI
+
independent kernel architecture
+
independent userspace
```

Existing interfaces will be adopted when they are technically useful and well established.

Differences may also be introduced when there is a clear architectural reason to do so.

The priority is to build a coherent, understandable system that progressively becomes capable of running real software.

### 38.1 Cross-port review rules

Keep files small by giving each one a single responsibility. Use x86 as a reference for how to divide the work, not as a list of files every CPU must implement. For example, a RISC-V port needs a trap entry point, not an x86 IDT.

For each change, ask **what would make this code change?**

| If the change is about… | Put it in… | Examples |
| --- | --- | --- |
| The CPU architecture | `arch/<arch>/` | Entry code, exception vectors, context save/restore, page tables and TLB operations |
| The board or boot environment | Platform setup for the selected target | Device discovery, MMIO base addresses, IRQ routing, clocks and firmware calls |
| A peripheral | `drivers/<subsystem>/` | Register offsets, access widths, FIFO status and character transmission |
| The presentation of diagnostics | Console or logging code above the driver | Number formatting, prefixes and shell messages |

Put driver interfaces used outside their implementation in `include/driver/<subsystem>/`.
For example, `drivers/console/pl011.c`, the board and the host test all include
`<driver/console/pl011.h>`. Keep private headers beside the driver. Reserve
`include/kernel/` for kernel interfaces, not peripheral-specific headers.

Keep the kernel version common to all targets. Where a diagnostic shell exists, preserve its prompt, command syntax, help format and error messages. Expose only commands the target supports.

### 38.2 Boot and assembly

- Name the entry source `arch/<arch>/boot/boot.s` by default. The linker selects the entry **symbol** (`_start`), not the source filename.
- Assemble plain `.s` files directly. Use `.S` only for a concrete preprocessing need, such as sharing generated context offsets with C. Explain that dependency in the change.
- Keep stack and BSS setup and the handoff to C in the bootstrap. Separate exception entry, dispatch, device access and test probes from it.
- Distinguish synchronous exceptions from asynchronous IRQs. Install a diagnostic exception path before enabling paging. Keep IRQs masked until their handlers and interrupt sources are ready. Early memory discovery and a polling console do not require a timer IRQ.

### 38.3 Early console and board support

For a test target, start with the smallest console that can report boot failures. Poll the transmitter; do not require a heap, scheduler, IRQ subsystem or full TTY to print a diagnostic.

For example, on the A0 QEMU `virt` target, **the board chooses `0x09000000`; the PL011 driver knows how to send a byte**. The driver lives in `drivers/console/pl011.c`, alongside `serial_16550.c` and `vga_text.c`. Keep hexadecimal formatting out of the UART driver.

A new board needs its own integration and validation. Reuse the peripheral driver when its register interface is compatible. Isolate actual hardware differences in a variant or a separate driver. Do not build a device framework for hypothetical boards.

### 38.4 Before merging a port or driver change

- [ ] Can a different board supply its own resources without editing generic peripheral code?
- [ ] Are driver headers in the driver namespace or private to the driver, with matching build dependencies?
- [ ] Does each assembly file need its chosen suffix? Are boot probes separate from normal startup?
- [ ] Does the port document its tested board, boot assumptions and unsupported features?
- [ ] Do tests check the expected serial output and a failure path, rather than QEMU exit alone?
- [ ] Do the existing targets still build and pass their regression tests?

---

## 39. Current State

The main CZK_x86 foundation currently includes:

```text
boot
interrupts
memory management
dynamic memory
task scheduling
blocking
filesystem abstraction
system calls
privilege infrastructure
bare-metal execution
```

The next major architectural milestone is stable **Ring 3** execution.

That milestone will open the path toward real processes, ELF loading, userspace, CLibC, and eventually a complete operating system built around Cruzeiro Kernel.