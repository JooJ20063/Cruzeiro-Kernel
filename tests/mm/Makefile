
CC ?= gcc

ROOT := ../..
BUILD := $(ROOT)/build/tests/mm

CPPFLAGS := -idirafter $(ROOT)/include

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

HEADERS := $(ROOT)/include/kernel/pmm.h \
           $(ROOT)/include/kernel/multiboot2.h

TARGET := $(BUILD)/test_pmm
SAN_TARGET := $(BUILD)/test_pmm_sanitize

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

test: $(TARGET)
	$(TARGET)

sanitize: $(SAN_TARGET)
	$(SAN_TARGET)

clean:
	rm -f $(TARGET) $(SAN_TARGET)

