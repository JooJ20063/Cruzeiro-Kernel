#!/usr/bin/env bash
# Build a snapshot, not a shared build/ tree or a potentially stale ISO.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
git ls-files -z --cached --others --exclude-standard |
    tar --null --no-recursion -T - -cf - | tar -xf - -C "$work"

failed=()
for arch in x86 riscv64 aarch64; do
    limit=10m
    if [[ $arch == x86 ]]; then limit=15m; fi
    printf '\n== CI: %s ==\n' "$arch"
    if timeout -k 15s "$limit" make -C "$work" -j4 ARCH="$arch" ci </dev/null; then
        printf 'PASS %s\n' "$arch"
    else
        printf 'FAIL %s (status %s)\n' "$arch" "$?" >&2
        failed+=("$arch")
        for log in "$work"/build/{mm,initrd}-qemu/*.log; do
            [[ $arch == x86 && -f $log ]] || continue
            printf "Last 50 lines of %s:\n" "$log"
            tail -n 50 "$log" | cat -v | sed "s/^/guest: /"
        done
    fi
done
if (( ${#failed[@]} )); then
    printf 'CI failed: %s\n' "${failed[*]}" >&2
    exit 1
fi
echo "CI passed: x86 riscv64 aarch64"
