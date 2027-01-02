# Cruzeiro Kernel (CZK)

**Cruzeiro Kernel (CZK)** is the kernel of the **Cruzeiro OS** project, developed for learning, experimentation and systems programming research.

The project is written mainly in **C and Assembly**.

## Architectures

- **CZK_x86** — 32-bit x86 kernel and current supported development target.
- **CZK_riscv64** — experimental [QEMU virt boot](#risc-v-boot-and-memory-rv0rv1rv2).
- **CZK_aarch64** — experimental [EL1 boot on QEMU virt](docs/AARCH64.md).
- **CZK_x86-64** — experimental source tree, currently frozen while the process model, ABI and userspace architecture are stabilized on x86.

## RISC-V boot and memory (RV0/RV1/RV2)

The experimental **CZK_riscv64** target boots a freestanding ELF in
supervisor mode on QEMU `virt`. The default target remains x86.
RV64 shares the version header and libk memory routines, not the x86
scheduler, PMM, virtual memory, initrd, or shell.

On Ubuntu 24.04:

```bash
sudo apt install build-essential python3 gcc-riscv64-unknown-elf binutils-riscv64-unknown-elf qemu-system-misc opensbi
make -j4 ARCH=riscv64
make ARCH=riscv64 run
make ARCH=riscv64 test
```

The run checks the initial handoff and trap return (RV0), reports RAM,
reservations and usable pages (RV1), then exhausts and restores the RV64
physical frame allocator twice (RV2) before powering off via SBI. No ISO or
GRUB is required. Use `make ARCH=riscv64 RV_RAM=256M run-serial` to vary
the default of 128 MiB. The [RV64 tests](docs/RISCV64.md) cover synthetic
device trees and four RAM sizes in QEMU.

## AArch64 boot (A0)

The experimental **CZK_aarch64** target boots an ELF on QEMU `virt`
(Cortex-A53, one CPU). No GRUB, firmware image or initrd is required.

```bash
sudo apt-get install --no-remove --no-install-recommends build-essential gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu qemu-system-arm
make ARCH=aarch64 check
make -j4 ARCH=aarch64 test
make ARCH=aarch64 run-serial
```

The expected final line is `A0: EL1 STACK BSS DTB UART TRAP OK`.
QEMU then powers off. See [A0](docs/AARCH64.md) for the boot contract,
toolchain options and negative exception test.

## Local CI (Linux, no Docker)

Run `make ci-all` in a trusted Git checkout. It builds a temporary copy of
the working tree (tracked files plus non-ignored new files), so stale objects
cannot mask failures and your build outputs stay intact. This is **not** a
security sandbox. It runs x86, RV64 and AArch64 in sequence with 15/10/10
minute limits. A failed job does not skip the others; any failure returns
a nonzero status. The temporary copy is removed on exit.

For one architecture, run `make ARCH=x86 ci`, `make ARCH=riscv64 ci` or
`make ARCH=aarch64 ci` directly in your checkout. These are the same checks
used in [GitHub Actions](.github/workflows/build.yml). `make ARCH=x86 test`
runs the host tests, ASan/UBSan, memory regression and initrd boot tests.

Install the toolchains above plus GNU Make, Bash, Git, GNU tar, coreutils,
ripgrep, Python 3, an x86 compiler with freestanding 32-bit support, binutils,
GRUB BIOS tools, xorriso, mtools, QEMU x86 and SeaBIOS. Use a writable,
executable temporary directory. The local runner never installs packages.

Optional on-demand user service (requires a running systemd user manager).
From the repository root:

```bash
mkdir -p ~/.config/systemd/user
install -m 0644 tools/systemd/cruzeiro-ci.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user start cruzeiro-ci.service
journalctl --user -u cruzeiro-ci.service -n 60 --no-pager
```

The unit expects `~/kernel`. For another checkout change `WorkingDirectory`
in the installed copy and reload the user manager. Start waits for the result;
use `journalctl --user -fu cruzeiro-ci.service` from a second terminal to follow
progress. No boot trigger, Git hook or self-hosted GitHub runner is installed.

## Current Status

CZK_x86 currently includes:

- GRUB / Multiboot2 boot
- GDT, IDT, ISR and IRQ infrastructure
- PIC and PIT
- PS/2 keyboard
- VGA text console
- COM1 serial console
- PMM and VMM
- Paging, null guard and kernel write protection
- Kernel heap
- VFS and RAMFS
- Preemptive task scheduler
- Sleep, wait queues and zombie lifecycle
- Lazy FPU context management
- TSS
- Ring 3 groundwork
- `int 0x80` syscall ABI
- libK memory primitives
- Kernel diagnostic shell
- Logging and panic infrastructure

## Build

Build the primary x86 kernel:

```bash
make
```

Validate the freestanding C sources:

```bash
make check
```

Create a bootable ISO:

```bash
make iso
```

The root Makefile prints one line per build step, followed by artifact
sizes and elapsed time. Use `make V=1 iso` to see the full commands and
GRUB output, or `NO_COLOR=1 make iso` for plain text. Redirected output
does not use color. Compiler and linker diagnostics are always visible.
The compact ISO build keeps the GRUB transcript in `build/grub-mkrescue.log`
and prints it on failure.

The x86 boot requires a matching versioned initrd. `make iso` generates
the manifest with the native C compiler (`HOSTCC`, default `cc`) and puts
`build/initrd-<version>.tar` in the ISO under `/boot/`. The generated GRUB
configuration uses that same filename.
Run `make test-initrd-qemu` to check successful and rejected boots.
See [D09 in the runtime guide](docs/RUNTIME.md#d09-versão-do-initrd).

Run with VGA:

```bash
make run
```

Run through the serial console:

```bash
make run-serial
```

## Project Structure

```text
arch/       Architecture-owned CPU, boot, MM and headers
boot/       Bootloader configuration
drivers/    Hardware-facing drivers
include/    Kernel-private public headers
kernel/     Architecture-independent kernel subsystems
libk/       Freestanding kernel runtime library
mk/         Build fragments
tests/      Kernel and embedded Ring 3 tests
uapi/       Kernel/userspace ABI headers
docs/       Architecture, runtime and development documentation
```

The primary x86 tree lives under:

```text
arch/x86/
```

The experimental 64-bit tree lives under:

```text
arch/x86_64/
```

## Documentation

- `docs/ARCHITECTURE.md`
- `docs/RUNTIME.md`
- `docs/DEVELOPMENT.md`
- `docs/TREE.md`
- `docs/ROADMAP.md`

## Userspace Direction

Cruzeiro OS is not intended to be a Linux clone.

The project will define its own syscall ABI while adopting POSIX-like interfaces where useful for portability. Planned userspace projects include:

- **CLibC** — Cruzeiro C Library
- **CPKG** — Cruzeiro Package Manager

The public ABI shared with future userspace components lives under:

```text
uapi/include/
```

## License

See `LICENSE`.
