# A0: bare-metal ELF on QEMU virt, one CPU at EL1.
CROSS_COMPILE ?= aarch64-linux-gnu-
QEMU_AARCH64 ?= qemu-system-aarch64
ARM_RAM ?= 128M
A64_DIR := $(BUILD_DIR)/aarch64
A64_ELF := $(A64_DIR)/czk_aarch64.elf
A64_CC := $(CROSS_COMPILE)gcc
A64_AS := $(CROSS_COMPILE)as
A64_FLAGS := -march=armv8-a -mgeneral-regs-only -mstrict-align -ffreestanding \
             -fno-pie -fno-stack-protector -std=c11 -O2 -Wall -Wextra -Werror \
             -Iarch/aarch64/include -Iinclude -Ilibk/include
A64_C := arch/aarch64/boot/main.c arch/aarch64/boot/dtb.c arch/aarch64/boot/power.c \
         arch/aarch64/boot/console.c arch/aarch64/platform/virt.c arch/aarch64/trap/exception.c \
         drivers/console/pl011.c libk/memory.c
A64_ASM := arch/aarch64/boot/boot.s arch/aarch64/trap/vectors.s arch/aarch64/trap/probe.s
A64_OBJS := $(addprefix $(A64_DIR)/,$(A64_ASM:.s=.o) $(A64_C:.c=.o))
A64_QEMU := $(QEMU_AARCH64) -machine virt,secure=off,virtualization=off -accel tcg \
           -cpu cortex-a53 -smp 1 -display none -monitor none -serial stdio \
           -nic none

.PHONY: all run run-serial test test-aarch64-qemu clean check size
all: $(A64_ELF)
	$(call finish,$<,AArch64 boot ELF ready)

$(A64_DIR)/%.o: %.s mk/aarch64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,AS,$<) $(A64_AS) -march=armv8-a $< -o $@

$(A64_DIR)/%.o: %.c mk/aarch64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,CC,$<) $(A64_CC) $(A64_FLAGS) -MMD -MP -c $< -o $@

A64_BAD := $(A64_DIR)/unexpected.elf
$(A64_BAD): $(filter-out %/trap/probe.o,$(A64_OBJS)) $(A64_DIR)/tests/aarch64/unexpected.o
$(A64_ELF): $(A64_OBJS)
$(A64_ELF) $(A64_BAD): arch/aarch64/linker.ld
	$(call step,LD,$@) $(CROSS_COMPILE)ld -z max-page-size=4096 \
		-T arch/aarch64/linker.ld -Map=$(@:.elf=.map) $(filter %.o,$^) -o $@

check: | build-banner
	$(call step,CHECK,AArch64 freestanding C) $(A64_CC) $(A64_FLAGS) -fsyntax-only $(A64_C)
	$(call finish,,Checks passed)

size: $(A64_ELF)
	$(Q)$(CROSS_COMPILE)size $<

run run-serial: $(A64_ELF)
	$(call step,QEMU,virt / Cortex-A53) $(A64_QEMU) -m $(ARM_RAM) -kernel $<

HOSTCC ?= cc
PL011_TEST := $(A64_DIR)/test-pl011
$(PL011_TEST): tests/drivers/pl011.c drivers/console/pl011.c include/driver/console/pl011.h mk/aarch64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,HOSTCC,$@) $(HOSTCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude $(filter %.c,$^) -o $@

.PHONY: test-pl011
test-pl011: $(PL011_TEST)
	$(call step,TEST,PL011 / host) timeout 5s $<

test: test-pl011 test-aarch64-qemu
test-aarch64-qemu: $(A64_ELF) $(A64_BAD)
	$(call step,TEST,AArch64 boot) sh tests/aarch64/boot.sh $(A64_DIR) \
		"$$(sed -n 's/^#define CZK_VERSION "\(.*\)"$$/\1/p' include/kernel/version.h)" $(A64_QEMU)
	$(call finish,$<,AArch64 QEMU passed)

clean:
	$(call step,CLEAN,$(A64_DIR)) rm -rf $(A64_DIR)

-include $(A64_OBJS:.o=.d)
