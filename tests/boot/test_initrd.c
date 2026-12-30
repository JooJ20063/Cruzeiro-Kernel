// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <kernel/initrd.h>

enum { BLOCK = 512, LENGTH = 6 * BLOCK };
static uint8_t image[LENGTH];
static unsigned visits, checks;

static void checksum(uint8_t *h)
{
    unsigned sum = 0;
    memset(h + 148, ' ', 8);
    for (unsigned i = 0; i < BLOCK; ++i) sum += h[i];
    assert(snprintf((char *)h + 148, 7, "%06o", sum) == 6);
}

static void entry(unsigned pos, const char *name, const char *data)
{
    uint8_t *h = image + pos;
    size_t n = strlen(data);
    assert(n <= BLOCK && strlen(name) < 100 && pos <= LENGTH - 2 * BLOCK);
    memset(h, 0, 2 * BLOCK);
    memcpy(h, name, strlen(name));
    assert(snprintf((char *)h + 124, 12, "%011o", (unsigned)n) == 11);
    h[156] = '0';
    memcpy(h + 257, "ustar\00000", 8);
    memcpy(h + BLOCK, data, n);
    checksum(h);
}

static int visit(const char *path, uint8_t directory, uintptr_t data, uint32_t size)
{
    assert(!directory && !strcmp(path, "bin/hello"));
    assert(size == 3 && !memcmp((const void *)data, "abc", 3));
    ++visits;
    return 0;
}

static void check(unsigned size, const char *reason)
{
    visits = 0;
    const char *err = initrd_load(image, size, visit);
    if (reason) {
        assert(err && strstr(err, reason));
        assert(!visits); /* Even when the invalid manifest follows a payload. */
    } else {
        assert(!err && visits == 1);
    }
    ++checks;
}

int main(void)
{
    uint8_t *second = image + 2 * BLOCK;
    entry(0, "bin/hello", "abc");
    check(LENGTH, "missing manifest");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    check(LENGTH, NULL);
    check(LENGTH - 1, "archive length");
    check(3 * BLOCK, "truncated entry");
    check(4 * BLOCK, "missing archive trailer");
    check(5 * BLOCK, "archive trailer");
    image[LENGTH - 1] = 1;
    check(LENGTH, "archive trailer");
    image[LENGTH - 1] = 0;

    second[100] ^= 1;
    check(LENGTH, "USTAR header");
    memcpy(second + 124, "77777777777", 12);
    checksum(second);
    check(LENGTH, "USTAR header");
    memcpy(second + 124, "0000000x000", 12);
    checksum(second);
    check(LENGTH, "USTAR header");

    entry(2 * BLOCK, "./" INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    check(LENGTH, "invalid path");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, "");
    check(LENGTH, "invalid manifest");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MANIFEST "x\n");
    check(LENGTH, "invalid manifest");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MAGIC "arch=" CZK_ARCH "\nversion=\n");
    check(LENGTH, "invalid manifest");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    second[BLOCK + sizeof(INITRD_MAGIC)] = 0;
    check(LENGTH, "invalid manifest");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    second[156] = '2';
    checksum(second);
    check(LENGTH, "unsupported entry");
    entry(2 * BLOCK, INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    entry(0, INITRD_MANIFEST_PATH, INITRD_MANIFEST);
    check(LENGTH, "duplicate manifest");
    entry(2 * BLOCK, "bin/hello", "abc");
    check(LENGTH, NULL);
    printf("%u initrd checks passed\n", checks);
    return 0;
}
