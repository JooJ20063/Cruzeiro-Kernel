.DEFAULT_GOAL := all
ARCH ?= x86
BUILD_DIR := build
KERNEL_X86 := czk_x86.bin
ISO_IMAGE := cruzeiro.iso

include mk/output.mk

ifeq ($(ARCH),aarch64)
include mk/aarch64.mk
else ifeq ($(ARCH),riscv64)
include mk/riscv64.mk
else ifeq ($(ARCH),x86)
include mk/x86.mk
include mk/image.mk

.PHONY: all clean check size

all: $(KERNEL_X86)
	$(call finish,$(KERNEL_X86),Kernel ready)

check: | build-banner
	$(call step,CHECK,freestanding C) $(CC) $(CPPFLAGS) $(CFLAGS) -fsyntax-only $(C_SRCS)
	$(call finish,,Checks passed)

size: $(KERNEL_X86)
	$(Q)ls -la $(KERNEL_X86)
	$(Q)size $(KERNEL_X86)

clean:
	$(call step,CLEAN,build and ISO) rm -f $(KERNEL_X86) $(ISO_IMAGE)
	$(Q)rm -rf $(BUILD_DIR) $(ISO_DIR)
else
$(error Unsupported ARCH '$(ARCH)'; CZK_x86-64 remains experimental)
endif

include mk/ci.mk
