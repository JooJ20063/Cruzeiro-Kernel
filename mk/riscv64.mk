# RV0/RV1/RV2: OpenSBI payload for the single-hart QEMU virt machine.
CROSS_COMPILE ?= riscv64-unknown-elf-
QEMU_RISCV64 ?= qemu-system-riscv64
RISCV_BIOS ?= default
RV_DIR := $(BUILD_DIR)/riscv64
RV_ELF := $(RV_DIR)/czk_riscv64.elf
RV_CC := $(CROSS_COMPILE)gcc
RV_FLAGS := -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany -mno-relax \
            -ffreestanding -fno-pie -fno-stack-protector -Iinclude -Ilibk/include
RV_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
RV_C := arch/riscv64/boot/main.c arch/riscv64/boot/memory.c arch/riscv64/mm/pmm.c libk/memory.c
RV_OBJS := $(RV_DIR)/arch/riscv64/boot/start.o $(addprefix $(RV_DIR)/,$(RV_C:.c=.o))
RV_RAM ?= 128M
rv_qemu = $(QEMU_RISCV64) -machine virt -accel tcg -m $(1) -smp 1 -bios $(RISCV_BIOS) \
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
	$(call step,QEMU,virt / OpenSBI) $(call rv_qemu,$(RV_RAM))

test: test-riscv64-host test-riscv64-qemu

HOSTCC ?= cc
RV_TEST_SRC := tests/riscv64/memory_test.c arch/riscv64/boot/memory.c arch/riscv64/mm/pmm.c
RV_TEST_FLAGS := -std=c11 -Wall -Wextra -Werror -Iarch/riscv64/boot -Iarch/riscv64/mm -Ilibk/include
RV_HOST := $(RV_DIR)/test-memory

.PHONY: test-riscv64-host test-riscv64-sanitize
$(RV_HOST): $(RV_TEST_SRC) arch/riscv64/boot/memory.h arch/riscv64/mm/pmm.h libk/include/libk/memory.h mk/riscv64.mk | build-banner
	$(Q)mkdir -p $(dir $@)
	$(call step,HOSTCC,$@) $(HOSTCC) $(RV_TEST_FLAGS) -O2 $(RV_TEST_SRC) -o $@

test-riscv64-host: $(RV_HOST)
	$(call step,TEST,FDT + PMM / host) $<

test-riscv64-sanitize: | build-banner
	$(Q)mkdir -p $(RV_DIR)
	$(call step,HOSTCC,FDT + PMM sanitizers) $(HOSTCC) $(RV_TEST_FLAGS) -O1 -g \
		-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
		$(RV_TEST_SRC) -o $(RV_HOST)-sanitize
	$(call step,TEST,FDT + PMM sanitizers) $(RV_HOST)-sanitize

# timeout runs QEMU in a separate process group. Keep the test UART
# off the controlling terminal's input so job control cannot stop QEMU.
test-riscv64-qemu: $(RV_ELF)
	$(call step,TEST,RV64 boot) set -e; for mib in 64 128 256 512; do \
		log="$(RV_DIR)/boot-$$mib.log"; \
		if [ "$$mib" = 128 ]; then log="$(RV_LOG)"; fi; \
		timeout -k 5s 30s $(call rv_qemu,$${mib}M) </dev/null >"$$log" 2>&1 || \
			{ rc=$$?; printf 'RV64: QEMU %s MiB failed (exit %s, log: %s)\n' \
				"$$mib" "$$rc" "$$log" >&2; cat "$$log" >&2; exit $$rc; }; \
		python3 tests/riscv64/check_map.py "$$log" "$$mib" || \
			{ cat "$$log" >&2; exit 1; }; \
	done
	$(call finish,$<,RV64 QEMU passed)

clean:
	$(call step,CLEAN,$(RV_DIR)) rm -rf $(RV_DIR)

-include $(RV_OBJS:.o=.d)
