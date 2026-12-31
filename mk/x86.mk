CC ?= gcc
HOSTCC ?= cc
AS ?= as
LD ?= ld

CPPFLAGS := -Iinclude -Ilibk/include -Iuapi/include -Iarch/x86/include
CFLAGS ?= -m32 -ffreestanding -Wall -Wextra -Werror
override CFLAGS += -mno-sse -mno-sse2 -mno-mmx
ASFLAGS ?= --32
LDFLAGS ?= -m elf_i386 -T arch/x86/linker.ld
DEPFLAGS := -MMD -MP

USER_ELF_DIR := $(BUILD_DIR)/userspace
USER_PROGRAM_NAMES := hello execprobe stackprobe
USER_PROGRAM_OBJS := $(addprefix $(USER_ELF_DIR)/,$(addsuffix .o,$(USER_PROGRAM_NAMES)))
USER_PROGRAMS := $(addprefix $(USER_ELF_DIR)/,$(USER_PROGRAM_NAMES))
USER_CRT0_OBJ := $(USER_ELF_DIR)/crt0.o
INITRD_ROOT := $(BUILD_DIR)/initrd-root
# Expand the C macro (including aliases) without duplicating the version.
# Accept only a single filename-safe token before using it in Make or GRUB.
INITRD_VERSION := $(shell echo CZK_INITRD_VERSION | \
	$(HOSTCC) -E -P -x c -include include/kernel/version.h - | \
	LC_ALL=C sed -n 's/^"\([A-Za-z0-9][A-Za-z0-9._+-]*\)"$$/\1/p')
INITRD_NAME := initrd-$(INITRD_VERSION).tar
INITRD_IMAGE := $(BUILD_DIR)/$(INITRD_NAME)
USER_CPPFLAGS := -Iuapi/include
USER_CFLAGS := -m32 -ffreestanding -Wall -Wextra -Werror -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables

C_SRCS := \
	libk/memory.c \
	drivers/console/serial_16550.c \
	drivers/console/vga_text.c \
	kernel/core/main.c \
	kernel/core/klog.c \
	kernel/core/panic.c \
	kernel/mm/pmm.c \
	kernel/mm/kmalloc.c \
	kernel/fs/vfs.c \
	kernel/fs/fd.c \
	kernel/fs/initrd.c \
	kernel/fs/ramfs.c \
	kernel/fs/devfs.c \
	kernel/fs/tty.c \
	kernel/exec/elf32.c \
	kernel/sched/process.c \
	kernel/sched/task.c \
	kernel/debug/ring0_shell.c \
	kernel/debug/shell_dispatch.c \
	kernel/debug/shell_cmd_fault.c \
	kernel/debug/shell_cmd_tty_tests.c \
	kernel/debug/shell_cmd_tty.c \
	kernel/debug/shell_cmd_ring3.c \
	kernel/debug/shell_cmd_tasks.c \
	kernel/debug/mm_pressure.c \
	kernel/debug/shell_cmd_memory.c \
	kernel/debug/shell_cmd_elf.c \
	kernel/debug/shell_cmd_fs.c \
	kernel/debug/shell_parse.c \
	kernel/syscall/syscall.c \
	kernel/uaccess/uaccess.c \
	arch/x86/mm/vmm.c \
	arch/x86/mm/paging.c \
	arch/x86/mm/protection.c \
	arch/x86/mm/tlb.c \
	arch/x86/cpu/idt.c \
	arch/x86/cpu/irq.c \
	arch/x86/cpu/pic.c \
	arch/x86/cpu/fpu.c \
	arch/x86/cpu/tss.c

ASM_SRCS := \
	arch/x86/boot/boot.s \
	arch/x86/boot/gdt.s \
	arch/x86/boot/isr.s \
	arch/x86/boot/irq.s \
	arch/x86/boot/idt_descriptor.s \
	tests/ring3/user_test.s \
	tests/ring3/enter_ring3.s

C_OBJS := $(addprefix $(BUILD_DIR)/,$(C_SRCS:.c=.o))
ASM_OBJS := $(addprefix $(BUILD_DIR)/,$(ASM_SRCS:.s=.o))
OBJS := $(C_OBJS) $(ASM_OBJS)
DEPS := $(C_OBJS:.o=.d)

.SECONDARY: $(USER_PROGRAM_OBJS)

$(KERNEL_X86): $(OBJS) arch/x86/linker.ld
	$(call step,LD,$@) $(LD) $(LDFLAGS) -o $@ $(OBJS)

$(BUILD_DIR)/%.o: %.c | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,CC,$<) $(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MF $(@:.o=.d) -MT $@ -c $< -o $@

$(BUILD_DIR)/%.o: %.s | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,AS,$<) $(AS) $(ASFLAGS) $< -o $@

$(USER_CRT0_OBJ): tests/elf/crt0.s | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,AS,$<) $(AS) $(ASFLAGS) $< -o $@

$(USER_ELF_DIR)/%.o: tests/elf/%.c | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,CC,$<) $(CC) $(USER_CPPFLAGS) $(USER_CFLAGS) -c $< -o $@

$(USER_ELF_DIR)/%: $(USER_ELF_DIR)/%.o $(USER_CRT0_OBJ) tests/elf/user.ld
	$(call step,USER,bin/$(@F)) $(LD) -m elf_i386 -T tests/elf/user.ld -o $@ $(USER_CRT0_OBJ) $<

$(BUILD_DIR)/initrd-manifest: tools/initrd_manifest.c include/kernel/initrd.h include/kernel/version.h | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,HOSTCC,$<) $(HOSTCC) -std=c11 -Wall -Wextra -Werror -idirafter include $< -o $@

$(INITRD_IMAGE): $(USER_PROGRAMS) $(BUILD_DIR)/initrd-manifest mk/x86.mk
	$(Q)test "$(words $(INITRD_VERSION))" = 1 || { echo "Invalid CZK_INITRD_VERSION" >&2; exit 1; }
	$(call step,INITRD,$(@F)) rm -rf $(INITRD_ROOT)
	$(Q)mkdir -p $(INITRD_ROOT)/bin
	$(Q)cp $(USER_PROGRAMS) $(INITRD_ROOT)/bin/
	$(Q)$(BUILD_DIR)/initrd-manifest > $(INITRD_ROOT)/initrd.manifest
	$(Q)tar --format=ustar -C $(INITRD_ROOT) -cf $@.tmp initrd.manifest $(addprefix bin/,$(USER_PROGRAM_NAMES))
	$(Q)mv $@.tmp $@

-include $(DEPS)
