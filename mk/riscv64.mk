# RV0: OpenSBI payload for the single-hart QEMU virt machine.
CROSS_COMPILE ?= riscv64-unknown-elf-
QEMU_RISCV64 ?= qemu-system-riscv64
RISCV_BIOS ?= default
RV_DIR := $(BUILD_DIR)/riscv64
RV_ELF := $(RV_DIR)/czk_riscv64.elf
RV_CC := $(CROSS_COMPILE)gcc
RV_FLAGS := -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany -mno-relax \
            -ffreestanding -fno-pie -fno-stack-protector -Iinclude -Ilibk/include
RV_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
RV_C := arch/riscv64/boot/main.c libk/memory.c
RV_OBJS := $(RV_DIR)/arch/riscv64/boot/start.o $(addprefix $(RV_DIR)/,$(RV_C:.c=.o))
RV_RUN = $(QEMU_RISCV64) -machine virt -accel tcg -m 128M -smp 1 -bios $(RISCV_BIOS) \
         -display none -monitor none -serial stdio -nic none -kernel $(RV_ELF)
RV_LOG := $(RV_DIR)/boot.log

.PHONY: all run run-serial test test-riscv64-qemu clean check size
all: $(RV_ELF)
	$(call finish,$<,RV64 boot ELF ready)

$(RV_DIR)/%.o: %.S mk/riscv64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,AS,$<) $(RV_CC) $(RV_FLAGS) -MMD -MP -c $< -o $@

$(RV_DIR)/%.o: %.c mk/riscv64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,CC,$<) $(RV_CC) $(RV_FLAGS) $(RV_CFLAGS) -MMD -MP -c $< -o $@

$(RV_ELF): $(RV_OBJS) arch/riscv64/linker.ld
	$(call step,LD,$@) $(RV_CC) $(RV_FLAGS) -nostdlib -static -Wl,--build-id=none \
		-T arch/riscv64/linker.ld -Wl,-Map,$(@:.elf=.map) $(RV_OBJS) -o $@

check: | build-banner
	$(call step,CHECK,RV64 freestanding C) $(RV_CC) $(RV_FLAGS) $(RV_CFLAGS) -fsyntax-only $(RV_C)
	$(call finish,,Checks passed)

size: $(RV_ELF)
	$(Q)$(CROSS_COMPILE)size $<

run run-serial: $(RV_ELF)
	$(call step,QEMU,virt / OpenSBI) $(RV_RUN)

test: test-riscv64-qemu
test-riscv64-qemu: $(RV_ELF)
	$(call step,TEST,RV64 boot) timeout -k 5s 30s $(RV_RUN) >$(RV_LOG) 2>&1 || \
		{ rc=$$?; cat $(RV_LOG) >&2; exit $$rc; }
	$(Q)tr -d '\r' <$(RV_LOG) | grep -Fx 'RV0: STACK BSS DTB LIBK TRAP OK' || \
		{ cat $(RV_LOG) >&2; exit 1; }
	$(call finish,$<,RV64 QEMU passed)

clean:
	$(call step,CLEAN,$(RV_DIR)) rm -rf $(RV_DIR)

-include $(RV_OBJS:.o=.d)
