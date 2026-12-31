/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "memory.h"

/* Build FDT v17 fixtures without dtc or a host libfdt dependency. */
static uint8_t blob[8192];
static unsigned pos, tree;
static struct rv_memory map;
static const char keys[] =
    "#address-cells\0#size-cells\0reg\0status\0device_type\0ranges\0size\0";
#define DTB 0x80700000ULL
#define TOP 0x80201234ULL

static void put(unsigned off, uint32_t v) {
    assert(off <= sizeof(blob) - 4);
    for (unsigned i = 0; i < 4; ++i) blob[off+i] = (uint8_t)(v >> (24 - 8*i));
}

static void word(uint32_t v) { put(pos, v); pos += 4; }

static void data(const char *s, unsigned n) {
    assert(n <= sizeof(blob) - pos);
    memcpy(blob + pos, s, n);
    pos += (n + 3) & ~3U;
}

static void begin(const char *name) {
    word(1);
    data(name, strlen(name) + 1);
}

static void end(void) { word(2); }

static void prop(const char *name, unsigned len) {
    unsigned i = 0;
    while (i < sizeof(keys) && strcmp(keys + i, name)) i += strlen(keys + i) + 1;
    assert(i < sizeof(keys));
    word(3); word(len); word(i);
}

static void widths(unsigned ac, unsigned sc) {
    prop("#address-cells", 4); word(ac);
    prop("#size-cells", 4); word(sc);
}

static void start(unsigned ac, unsigned sc) {
    memset(blob, 0, sizeof(blob));
    put(0, 0xd00dfeed); put(16, 40); put(20, 17); put(24, 16);
    pos = 40;
    word(0); word(0x80500001); word(0); word(1); /* one reserved byte */
    pos += 16; /* terminator */
    tree = pos;
    put(8, tree);
    begin("");
    widths(ac, sc);
}

static void finish(void) {
    end(); word(9);
    put(36, pos - tree); put(12, pos); put(32, sizeof(keys));
    data(keys, sizeof(keys));
    put(4, pos);
}

static void bank(void) {
    begin("memory@80000000");
    prop("device_type", 7); data("memory", 7);
}

static void simple(void) {
    start(1, 1);
    bank();
    prop("reg", 8); word(RV_RAM_BASE); word(0x800000);
    end();
}

static void reject(size_t bytes, uint64_t pa) {
    map.usable_pages = 1;
    assert(rv_memory_map(&map, blob, bytes, pa, TOP));
    assert(!map.ram.count && !map.reserved.count && !map.usable.count && !map.usable_pages);
}

static void expect(unsigned i, uint64_t start_addr, uint64_t end_addr) {
    assert(i < map.usable.count);
    assert(map.usable.items[i].start == start_addr && map.usable.items[i].end == end_addr);
}

static void test_intervals(void) {
    start(2, 2);
    bank();
    prop("reg", 48);
    word(1); word(1); word(0); word(0x4000); /* >4 GiB, partial first/last pages */
    word(0); word(0x80400000); word(0); word(0x400000);
    word(0); word(RV_RAM_BASE); word(0); word(0x500000);
    end();
    begin("memory@90000000");
    prop("reg", 16); word(0); word(0x90000000); word(0); word(0x400000);
    prop("status", 9); data("disabled", 9);
    end();
    begin("reserved-memory"); widths(2, 2); prop("ranges", 0);
    begin("buffer@80500000");
    prop("reg", 32);
    word(0); word(0x80500000); word(0); word(4097);
    word(0); word(0x804fffff); word(0); word(3);
    end();
    begin("inactive");
    prop("status", 9); data("disabled", 9);
    end(); end(); word(4);
    finish();
    assert(!rv_memory_map(&map, blob, pos, DTB, TOP));
    assert(map.dtb_size == pos && map.ram.count == 2 && map.reserved.count == 3);
    assert(map.usable.count == 4);
    expect(0, 0x80202000, 0x804ff000);
    expect(1, 0x80502000, DTB);
    expect(2, DTB + 4096, 0x80800000);
    expect(3, 0x100001000ULL, 0x100004000ULL);
    assert(map.usable_pages == 1536 - 2 - 3 - 1 + 3);
}

static void test_mixed_widths(void) {
    for (unsigned ac = 1; ac <= 2; ++ac) {
        unsigned sc = 3 - ac;
        start(ac, sc);
        bank();
        prop("status", 5); data("okay", 5);
        prop("reg", 12);
        if (ac == 2) word(0);
        word(RV_RAM_BASE);
        if (sc == 2) word(0);
        word(0x800000);
        end(); finish();
        assert(!rv_memory_map(&map, blob, pos, DTB, TOP));
        assert(map.usable_pages == 1532);
    }
}

static void test_bounds(void) {
    simple(); finish();
    assert(!rv_memory_map(&map, blob, pos, DTB, TOP));
    assert(map.usable_pages == 1536 - 2 - 1 - 1);
    expect(0, 0x80202000, 0x80500000);
    expect(1, 0x80501000, DTB);
    for (unsigned i = 0; i < pos; ++i) reject(i, DTB);
    reject(pos, DTB + 1);
    reject(pos, 0x80800000);
    reject(pos, RV_KERNEL_BASE);
    reject(pos, UINT64_MAX - 7);
    const uint32_t bad[][2] = {
        {0, 0}, {4, 39}, {8, 76}, {12, UINT32_MAX}, {16, 41},
        {20, 16}, {24, 18}, {32, UINT32_MAX}, {36, 7}, {36, UINT32_MAX},
        {56, 1}, /* reservation without terminator */
        {tree, 2}, {tree+8, 99}, {tree+12, UINT32_MAX},
        {tree+16, sizeof(keys)}, {tree+20, 3}
    };
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        simple(); finish(); put(bad[i][0], bad[i][1]); reject(pos, DTB);
    }
}

static void test_rejections(void) {
    start(2, 2); bank(); prop("reg", 8); word(0); word(1); end(); finish();
    reject(pos, DTB);
    simple(); begin("reserved-memory"); widths(1, 1); prop("ranges", 0);
    begin("dynamic"); prop("size", 4); word(4096); end(); end(); finish();
    reject(pos, DTB);
    simple(); finish(); put(40, UINT32_MAX); put(44, UINT32_MAX);
    reject(pos, DTB);
    simple(); finish(); put(44, RV_RAM_BASE); put(52, 0x800000);
    reject(pos, DTB); /* no pages left */
    simple(); begin("reserved-memory"); widths(1, 1); prop("ranges", 0);
    begin("holes"); prop("reg", 8 * RV_RANGE_LIMIT);
    for (unsigned i = 0; i < RV_RANGE_LIMIT; ++i) {
        word(0x80300000 + 8192*i); word(1);
    }
    end(); end(); finish();
    reject(pos, DTB);
    simple();
    for (unsigned i = 0; i < 40; ++i) begin("child");
    for (unsigned i = 0; i < 40; ++i) end();
    finish(); reject(pos, DTB);
}

int main(void) {
    test_intervals();
    test_mixed_widths();
    test_bounds();
    test_rejections();
    puts("RV1 host: BANKS RESERVATIONS ALIGNMENT BOUNDS OVERFLOW CAPACITY OK");
    return 0;
}
