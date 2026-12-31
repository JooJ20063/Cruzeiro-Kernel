GRUB_CFG := boot/grub/grub.cfg
ISO_DIR := iso

.PHONY: iso run run-serial

iso: $(KERNEL_X86) $(INITRD_IMAGE) $(GRUB_CFG)
	@mkdir -p $(ISO_DIR)/boot/grub
	sed 's/@INITRD_NAME@/$(INITRD_NAME)/g' $(GRUB_CFG) > $(ISO_DIR)/boot/grub/grub.cfg
	# Package only the current build, never stale initrds from an earlier ISO.
	grub-mkrescue -o $(ISO_IMAGE) -J -graft-points \
		/boot/$(KERNEL_X86)=$(KERNEL_X86) \
		/boot/$(INITRD_NAME)=$(INITRD_IMAGE) \
		/boot/grub/grub.cfg=$(ISO_DIR)/boot/grub/grub.cfg

run: iso
	qemu-system-i386 -cdrom $(ISO_IMAGE) -boot d

run-serial: iso
	qemu-system-i386 -cdrom $(ISO_IMAGE) -boot d -m 128M -nographic

.PHONY: test-mm-qemu
QEMU_I386 ?= qemu-system-i386
MM_CYCLES ?= 2
test-mm-qemu: iso
	python3 tests/mm/qemu_serial.py --qemu "$(QEMU_I386)" --iso "$(ISO_IMAGE)" \
		--log-dir "$(BUILD_DIR)/mm-qemu" --cycles "$(MM_CYCLES)"

.PHONY: test-initrd-qemu
test-initrd-qemu: $(KERNEL_X86) $(INITRD_IMAGE)
	python3 tests/boot/initrd_qemu.py --qemu "$(QEMU_I386)" --kernel "$(KERNEL_X86)" \
		--archive "$(INITRD_IMAGE)" --log-dir "$(BUILD_DIR)/initrd-qemu"
