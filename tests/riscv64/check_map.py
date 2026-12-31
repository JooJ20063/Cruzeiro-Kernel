# SPDX-License-Identifier: Apache-2.0
"""Check the single-bank QEMU virt boot against the RAM requested by the test."""

import re
import sys
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit("RV64: " + message)


def check(log, mib):
    lines = log.splitlines()
    for marker in ("RV0: STACK BSS DTB LIBK TRAP OK", "RV1: RAM RESERVED USABLE OK",
                   "RV2: ALLOC RW OOM INVALID REUSE RELEASE OK"):
        require(lines.count(marker) == 1, "missing or repeated " + marker)
    require("FAIL" not in log, "unexpected boot failure")
    handoff = re.search(r"dtb=(0x[\da-fA-F]+) sp=(0x[\da-fA-F]+)", log)
    count = re.search(r"^RV1: pages=(0x[\da-fA-F]+)$", log, re.M)
    size = re.search(r"^RV1: dtb_bytes=(0x[\da-fA-F]+)$", log, re.M)
    require(handoff and count and size, "missing handoff or page count")
    dtb, sp = (int(x, 16) for x in handoff.groups())

    def ranges(label, ordered=True):
        result = []
        for line in lines:
            if line.startswith(label + " "):
                start, end = (int(x, 16) for x in line.split()[1].split(".."))
                require(start < end and (not ordered or not result or result[-1][1] < start),
                        "invalid or overlapping " + label)
                result.append((start, end))
        return result

    base = 0x80000000
    limit = base + (mib << 20)
    require(ranges("RAM") == [(base, limit)], "wrong physical RAM size")
    reserved = ranges("RESERVED")
    require(0x80200000 < sp <= dtb < limit, "handoff outside RAM")
    require(any(a <= base and b >= sp for a, b in reserved), "firmware/stack exposed")
    dtb_end = dtb + int(size[1], 16)
    require(dtb < dtb_end <= limit and any(a <= dtb and b >= dtb_end for a, b in reserved),
            "DTB exposed")

    # Page-set oracle, independent of the interval subtraction used at boot.
    expected = set(range(base, limit, 4096))
    for a, b in reserved:
        expected.difference_update(range(max(base, a & ~4095), min(limit, b), 4096))
    actual = set()
    for a, b in ranges("USABLE"):
        require(base <= a < b <= limit and (a | b) % 4096 == 0, "bad page range")
        actual.update(range(a, b, 4096))
    require(actual and actual == expected and len(actual) == int(count[1], 16),
            "page accounting mismatch")
    print(f"RV1: {mib} MiB, {len(actual)} usable pages OK")

    # The bitmap covers RV1's entire page count. Its own backing pages must
    # be taken from the first interval large enough, never a reserved hole.
    bitmap_pages = (len(expected) + 32767) // 32768
    size = bitmap_pages * 4096
    first = next((a for a, b in ranges("USABLE") if b - a >= size), None)
    require(first is not None and ranges("BITMAP") == [(first, first + size)],
            "incorrect bitmap reservation")
    expected.difference_update(range(first, first + size, 4096))

    def counters(name):
        return [int(x, 16) for x in re.findall(
            rf"^RV2: {name}=(0x[\da-fA-F]+)$", log, re.M)]

    require(expected and counters("free") == [len(expected)]
            and counters("restored") == [len(expected)] * 2, "PMM counters")
    for label in ("ALLOC1", "ALLOC2"):
        seen = set()
        for a, b in ranges(label, ordered=False):
            require(base <= a < b <= limit and (a | b) % 4096 == 0,
                    "bad allocation run")
            for pa in range(a, b, 4096):
                require(pa not in seen, "duplicate allocation")
                seen.add(pa)
        require(seen == expected, label + " frame set mismatch")
    print(f"RV2: {mib} MiB, bitmap={bitmap_pages * 4} KiB, "
          f"{len(expected)} free frames, 2 cycles OK")


if __name__ == "__main__":
    check(Path(sys.argv[1]).read_text(), int(sys.argv[2]))
