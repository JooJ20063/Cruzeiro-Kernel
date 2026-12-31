/* SPDX-License-Identifier: Apache-2.0 */
#include "memory.h"

#define PAGE_MASK (RV_PAGE_SIZE - 1)
#define MAX_DEPTH 32U
#define HEADER_SIZE 40U

_Static_assert((RV_PAGE_SIZE & PAGE_MASK) == 0, "power-of-two page size");
_Static_assert(RV_KERNEL_BASE > RV_RAM_BASE, "firmware window");

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t cells(const uint8_t *p, unsigned n) {
    return n == 1 ? be32(p) : ((uint64_t)be32(p) << 32) | be32(p + 4);
}

/* Insert the union, merging overlaps and adjacency before checking capacity. */
static int insert(struct rv_ranges *ranges, uint64_t lo, uint64_t hi) {
    unsigned i = 0;
    while (i < ranges->count && ranges->items[i].end < lo) ++i;
    unsigned j = i;
    while (j < ranges->count && ranges->items[j].start <= hi) {
        if (ranges->items[j].start < lo) lo = ranges->items[j].start;
        if (ranges->items[j].end > hi) hi = ranges->items[j].end;
        ++j;
    }
    if (j == i) {
        if (ranges->count == RV_RANGE_LIMIT) return 0;
        for (unsigned k = ranges->count; k > i; --k)
            ranges->items[k] = ranges->items[k - 1];
        ++ranges->count;
    } else {
        unsigned dst = i + 1;
        while (j < ranges->count) ranges->items[dst++] = ranges->items[j++];
        ranges->count = dst;
    }
    ranges->items[i] = (struct rv_range){lo, hi};
    return 1;
}

static int add(struct rv_ranges *set, uint64_t base, uint64_t size) {
    return size && size <= UINT64_MAX - base && insert(set, base, base + size);
}

static int contains(const struct rv_ranges *set, uint64_t lo, uint64_t hi) {
    for (unsigned i = 0; i < set->count; ++i)
        if (set->items[i].start <= lo && hi <= set->items[i].end) return 1;
    return 0;
}

/* Round only after exclusion: even one reserved byte removes the whole page. */
static int emit(struct rv_memory *map, uint64_t lo, uint64_t hi) {
    if (lo > UINT64_MAX - PAGE_MASK) return 1;
    lo = (lo + PAGE_MASK) & ~PAGE_MASK;
    hi &= ~PAGE_MASK;
    if (lo >= hi) return 1;
    if (!insert(&map->usable, lo, hi)) return 0;
    map->usable_pages += (hi - lo) / RV_PAGE_SIZE;
    return 1;
}

static int subtract_reserved(struct rv_memory *map) {
    for (unsigned i = 0; i < map->ram.count; ++i) {
        uint64_t pos = map->ram.items[i].start, end = map->ram.items[i].end;
        for (unsigned j = 0; j < map->reserved.count; ++j) {
            struct rv_range r = map->reserved.items[j];
            if (r.start >= end) break;
            if (r.end <= pos) continue;
            if (pos < r.start && !emit(map, pos, r.start)) return 0;
            pos = r.end;
            if (pos >= end) break;
        }
        if (pos < end && !emit(map, pos, end)) return 0;
    }
    return map->usable_pages != 0;
}

static int equal(const uint8_t *s, const char *name) {
    while (*name && *s == (uint8_t)*name) { ++s; ++name; }
    return !*s && !*name;
}

static int memory_node(const uint8_t *s) {
    const char *base = "memory";
    while (*base && *s == (uint8_t)*base) { ++s; ++base; }
    return !*base && (!*s || *s == '@');
}

enum kind { ROOT, BANK, RESERVATIONS, CARVEOUT, OTHER };
struct node {
    enum kind kind;
    unsigned ac, sc;
    const uint8_t *reg;
    uint32_t length;
    int disabled, children, status_seen, type_seen, ranges_seen;
};

static const char *property(struct node *n, const uint8_t *name,
                            const uint8_t *value, uint32_t len) {
    if (n->kind == OTHER) return NULL;
    if (equal(name, "status")) {
        if (n->status_seen || !len || value[len-1]) return "status";
        n->status_seen = 1;
        n->disabled |= !((len == 5 && equal(value, "okay")) ||
                         (len == 3 && equal(value, "ok")));
    } else if (n->kind == ROOT || n->kind == RESERVATIONS) {
        if (equal(name, "#address-cells") || equal(name, "#size-cells")) {
            unsigned *field = equal(name, "#address-cells") ? &n->ac : &n->sc;
            if (*field || len != 4 || be32(value) < 1 || be32(value) > 2)
                return "cell width";
            *field = be32(value);
        } else if (n->kind == RESERVATIONS && equal(name, "ranges")) {
            if (len || n->ranges_seen) return "reserved ranges";
            n->ranges_seen = 1;
        }
    } else if (equal(name, "reg")) {
        if (n->reg) return "duplicate reg";
        n->reg = value;
        n->length = len;
    } else if (n->kind == BANK && equal(name, "device_type")) {
        if (n->type_seen || len != 7 || value[6] || !equal(value, "memory"))
            return "memory type";
        n->type_seen = 1;
    }
    return NULL;
}

static const char *finish_node(struct rv_memory *map, const struct node *n,
                               const struct node *root) {
    if (n->kind == ROOT && n->disabled) return "disabled root";
    if (n->disabled || n->kind == OTHER) return NULL;
    if (!root->ac || !root->sc) return "root cells";
    if (n->kind == ROOT) return NULL;
    if (n->kind == RESERVATIONS) {
        if (n->ac != root->ac || n->sc != root->sc || !n->ranges_seen)
            return "reserved layout";
        return NULL;
    }
    if (n->kind == BANK && !n->type_seen) return "missing memory type";
    /* Static reg is required. Never silently ignore a dynamic reservation. */
    unsigned stride = 4 * (root->ac + root->sc);
    if (!n->reg || !n->length || n->length % stride) return "reg";
    struct rv_ranges *set = n->kind == BANK ? &map->ram : &map->reserved;
    for (uint32_t off = 0; off < n->length; off += stride) {
        const uint8_t *p = n->reg + off;
        if (!add(set, cells(p, root->ac), cells(p + 4 * root->ac, root->sc)))
            return "range";
    }
    return NULL;
}

enum { BEGIN_NODE = 1, END_NODE = 2, PROP = 3, NOP = 4, END = 9 };

static const char *walk(struct rv_memory *map, const uint8_t *p, uint32_t size,
                        const uint8_t *strings, uint32_t names) {
    struct node stack[MAX_DEPTH];
    unsigned depth = 0;
    int seen_root = 0;
    uint32_t at = 0;
    while (size - at >= 4) {
        uint32_t token = be32(p + at);
        at += 4;
        if (token == NOP) continue;
        if (token == END)
            return seen_root && !depth && at == size ? NULL : "end";
        if (token == BEGIN_NODE) {
            if (depth == MAX_DEPTH) return "depth";
            const uint8_t *name = p + at;
            while (at < size && p[at]) ++at;
            if (at == size) return "node name";
            at = (at + 4U) & ~3U;
            struct node n = {.kind = OTHER};
            if (!depth) {
                if (seen_root || *name) return "root";
                seen_root = 1;
                n.kind = ROOT;
            } else {
                if (!*name) return "empty node";
                struct node *parent = &stack[depth - 1];
                parent->children = 1;
                n.disabled = parent->disabled;
                if (parent->kind == ROOT) {
                    if (memory_node(name)) n.kind = BANK;
                    else if (equal(name, "reserved-memory")) n.kind = RESERVATIONS;
                } else if (parent->kind == RESERVATIONS) n.kind = CARVEOUT;
            }
            stack[depth++] = n;
        } else if (token == END_NODE) {
            if (!depth) return "node underflow";
            const char *err = finish_node(map, &stack[--depth], stack);
            if (err) return err;
        } else if (token == PROP) {
            if (!depth || stack[depth-1].children || size - at < 8) return "property";
            uint32_t len = be32(p + at), key = be32(p + at + 4);
            at += 8;
            if (len > size - at || key >= names) return "property bounds";
            /* The strings block ends in NUL, so every valid offset is bounded. */
            const char *err = property(&stack[depth-1], strings + key, p + at, len);
            if (err) return err;
            at += (len + 3U) & ~3U;
        } else return "token";
    }
    return "missing end";
}

static const char *parse(struct rv_memory *map, const uint8_t *b, size_t bytes,
                         uint64_t pa, uint64_t kernel_end) {
    if (!b || bytes < HEADER_SIZE || (pa & 7) || pa < kernel_end ||
        kernel_end <= RV_KERNEL_BASE) return "handoff";
    uint32_t total = be32(b+4), tree = be32(b+8), strings = be32(b+12);
    uint32_t rsv = be32(b+16), names = be32(b+32), size = be32(b+36);
    if (be32(b) != 0xd00dfeed || total < HEADER_SIZE || total > bytes ||
        total > RV_DTB_LIMIT || pa > UINT64_MAX - total ||
        be32(b+20) != 17 || be32(b+24) > 17) return "header";
    if (rsv < HEADER_SIZE || (rsv & 7) || rsv > tree || (tree & 3) ||
        tree > strings || (size & 3) || size > strings - tree ||
        strings > total || !names || names > total - strings ||
        b[strings + names - 1]) return "blocks";
    map->dtb_size = total;
    if (!insert(&map->reserved, RV_RAM_BASE, kernel_end) ||
        !add(&map->reserved, pa, total)) return "boot reservations";
    for (;;) {
        if (tree - rsv < 16) return "reserve terminator";
        uint64_t base = cells(b+rsv, 2), len = cells(b+rsv+8, 2);
        rsv += 16;
        if (!base && !len) break;
        if (!add(&map->reserved, base, len)) return "reserve range";
    }
    const char *err = walk(map, b+tree, size, b+strings, names);
    if (err) return err;
    if (!contains(&map->ram, RV_RAM_BASE, kernel_end) ||
        !contains(&map->ram, pa, pa + total)) return "RAM coverage";
    if (!subtract_reserved(map)) return "usable ranges";
    return NULL;
}

const char *rv_memory_map(struct rv_memory *out, const void *blob, size_t bytes,
                          uint64_t dtb_pa, uint64_t kernel_end) {
    if (!out) return "output";
    *out = (struct rv_memory){0};
    const char *err = parse(out, blob, bytes, dtb_pa, kernel_end);
    if (err) *out = (struct rv_memory){0};
    return err;
}
