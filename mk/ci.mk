# Keep host setup outside the checks shared by Actions and local builds.
.PHONY: ci ci-all
ci-all:
	$(Q)bash tools/ci-all.sh

ifeq ($(ARCH),x86)
.PHONY: test ci-sanity
test:
	$(MAKE) -C tests/mm test
	UBSAN_OPTIONS=halt_on_error=1 $(MAKE) -C tests/mm sanitize
	timeout 5m $(MAKE) test-mm-qemu
	timeout 5m $(MAKE) test-initrd-qemu

ci:
	$(MAKE) ci-sanity
	$(MAKE) all
	$(MAKE) check
	grub-file --is-x86-multiboot2 $(KERNEL_X86)
	$(MAKE) test

ci-sanity:
	test "$$(rg -n '^void kernel_main\(' kernel/core/main.c | wc -l)" -eq 1
	rg -n '^#define MULTIBOOT2_TAG_END ' include/kernel/multiboot2.h
	rg -n '^#define MULTIBOOT2_TAG_MMAP ' include/kernel/multiboot2.h
	rg -n '^#define MULTIBOOT2_MMAP_AVAILABLE ' include/kernel/multiboot2.h
	rg -n 'struct multiboot2_tag\b' include/kernel/multiboot2.h
	rg -n 'struct multiboot2_tag_mmap\b' include/kernel/multiboot2.h
	rg -n 'struct multiboot2_mmap_entry\b' include/kernel/multiboot2.h
	rg -n '^#include <kernel/multiboot2.h>' kernel/mm/pmm.c
else
ci:
	$(MAKE) check
	$(MAKE) test
endif
