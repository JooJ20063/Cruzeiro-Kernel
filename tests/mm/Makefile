
CC ?= gcc

ROOT := ../..
BUILD := $(ROOT)/build/tests/mm

CPPFLAGS := -idirafter $(ROOT)/include \
            -idirafter $(ROOT)/arch/x86/include \
            -idirafter $(ROOT)/arch/x86_64/include

CFLAGS := -std=c11 \
          -O2 \
          -g \
          -Wall \
          -Wextra \
          -Werror \
          -fno-pie

LDFLAGS := -no-pie

PMM_SRC := $(ROOT)/kernel/mm/pmm.c
PMM_TEST := test_pmm.c

HEADERS := $(ROOT)/arch/x86/include/arch/mm_layout.h \
           $(ROOT)/include/kernel/pmm.h \
           $(ROOT)/include/kernel/multiboot2.h \
           $(ROOT)/include/kernel/irq_guard.h

TARGET := $(BUILD)/test_pmm
SAN_TARGET := $(BUILD)/test_pmm_sanitize
HEAP_SRC := $(ROOT)/kernel/mm/kmalloc.c $(ROOT)/kernel/fs/vfs.c $(ROOT)/kernel/fs/ramfs.c $(ROOT)/kernel/fs/initrd.c
HEAP_TEST := test_heap.c
HEAP_HEADERS := $(ROOT)/include/kernel/initrd.h $(ROOT)/include/kernel/version.h \
                $(ROOT)/arch/x86/include/arch/mm_layout.h \
                $(ROOT)/include/kernel/kmalloc.h \
                $(ROOT)/include/kernel/vmm.h \
                $(ROOT)/include/kernel/pmm.h \
                $(ROOT)/include/kernel/irq_guard.h \
                $(ROOT)/include/kernel/assert.h \
                $(ROOT)/include/kernel/panic.h \
                $(ROOT)/include/kernel/mm_account.h \
                $(ROOT)/include/kernel/ramfs.h \
                $(ROOT)/include/kernel/vfs.h
HEAP_TARGET := $(BUILD)/test_heap
HEAP_SAN_TARGET := $(BUILD)/test_heap_sanitize
ACCOUNT_TARGET := $(BUILD)/test_account
ACCOUNT_SAN_TARGET := $(BUILD)/test_account_sanitize
ACCOUNT_HEADERS := $(ROOT)/include/kernel/mm_account.h

INITRD_SRC := $(ROOT)/kernel/fs/initrd.c ../boot/test_initrd.c
INITRD_HEADERS := $(ROOT)/include/kernel/initrd.h $(ROOT)/include/kernel/version.h
INITRD_TARGET := $(BUILD)/test_initrd
INITRD_SAN_TARGET := $(BUILD)/test_initrd_sanitize

SAN_FLAGS := -fsanitize=address,undefined \
             -fno-omit-frame-pointer \
             -O1

.PHONY: all test sanitize clean

all: test

$(BUILD):
	mkdir -p $(BUILD)

$(TARGET): $(PMM_SRC) $(PMM_TEST) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) \
		$(PMM_SRC) $(PMM_TEST) \
		$(LDFLAGS) -o $@

$(SAN_TARGET): $(PMM_SRC) $(PMM_TEST) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(PMM_SRC) $(PMM_TEST) \
		$(LDFLAGS) $(SAN_FLAGS) -o $@

$(HEAP_TARGET): $(HEAP_SRC) $(HEAP_TEST) $(HEAP_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(HEAP_SRC) $(HEAP_TEST) $(LDFLAGS) -o $@

$(HEAP_SAN_TARGET): $(HEAP_SRC) $(HEAP_TEST) $(HEAP_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) $(HEAP_SRC) $(HEAP_TEST) \
		$(LDFLAGS) $(SAN_FLAGS) -o $@

$(ACCOUNT_TARGET): test_account.c $(ACCOUNT_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) test_account.c $(LDFLAGS) -o $@

$(ACCOUNT_SAN_TARGET): test_account.c $(ACCOUNT_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) test_account.c $(LDFLAGS) $(SAN_FLAGS) -o $@

$(INITRD_TARGET): $(INITRD_SRC) $(INITRD_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(INITRD_SRC) $(LDFLAGS) -o $@

$(INITRD_SAN_TARGET): $(INITRD_SRC) $(INITRD_HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) $(INITRD_SRC) $(LDFLAGS) -o $@

test: $(TARGET) $(HEAP_TARGET) $(ACCOUNT_TARGET) $(INITRD_TARGET)
	$(TARGET)
	$(HEAP_TARGET)
	$(ACCOUNT_TARGET)
	$(INITRD_TARGET)

sanitize: $(SAN_TARGET) $(HEAP_SAN_TARGET) $(ACCOUNT_SAN_TARGET) $(INITRD_SAN_TARGET)
	$(SAN_TARGET)
	$(HEAP_SAN_TARGET)
	$(ACCOUNT_SAN_TARGET)
	$(INITRD_SAN_TARGET)

clean:
	rm -f $(TARGET) $(SAN_TARGET) $(HEAP_TARGET) $(HEAP_SAN_TARGET) $(ACCOUNT_TARGET) $(ACCOUNT_SAN_TARGET) $(INITRD_TARGET) $(INITRD_SAN_TARGET)

