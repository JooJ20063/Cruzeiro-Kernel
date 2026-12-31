#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Arguments: output directory, required version, QEMU command and board flags.
set -eu
dir=$1
version=$2
shift 2

fail() {
    echo "A0: $1 ($log)" >&2
    cat "$log" >&2
    exit 1
}

boot() {
    log="$dir/$1.log"
    ram=$2
    elf=$3
    shift 3
    timeout -k 3s 15s "$@" -m "$ram" -kernel "$elf" </dev/null >"$log" 2>&1 ||
        fail "QEMU exit $?"
    grep -Fxq "[INF] Cruzeiro Kernel $version (CZK_aarch64)" "$log" || fail "banner"
    grep -Eq '^\[INF\] EL1 sp=0x[0-9A-F]{15}0 vbar=0x[0-9A-F]{16} dtb_bytes=0x[0-9A-F]{16}$' "$log" ||
        fail "boot state"
    [ "$(grep -c '^A0:' "$log")" = 1 ] || fail "expected one outcome"
}

for mib in 64 128 256 512; do
    boot "boot-$mib" "${mib}M" "$dir/czk_aarch64.elf" "$@"
    grep -Fxq 'A0: EL1 STACK BSS DTB UART TRAP OK' "$log" || fail "boot marker"
    echo "A0: $mib MiB, EL1 and BRK/ERET OK"
done

boot unexpected 128M "$dir/unexpected.elf" "$@"
grep -Eq '^A0: unexpected exception ESR_EL1=0x00000000F20000A1 ELR_EL1=0x[0-9A-F]{16} FAR_EL1=0x[0-9A-F]{16}$' "$log" ||
    fail "unrecognized breakpoint did not take the fatal path"
echo "A0: unexpected BRK rejected OK"
