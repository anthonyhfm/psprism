#!/bin/sh
set -eu

compiler=$1
gcc=$2
ld=$3
root=$4
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

"$gcc" -c "$root/tests/fixtures/native.S" -o "$tmp/native.o"
"$gcc" -c "$root/tests/fixtures/n3ds.S" -o "$tmp/n3ds.o"
"$ld" --entry=test_entry -T "$root/tests/fixtures/linked.ld" "$tmp/n3ds.o" "$tmp/native.o" -o "$tmp/guest.elf"
"$compiler" verify "$tmp/guest.elf" --backend n3ds
"$compiler" compile "$tmp/guest.elf" --backend n3ds -o "$tmp/atomic" --emit-asm "$tmp/asm"

test "$(dd if="$tmp/atomic/atomic.3dsx" bs=4 count=1 2>/dev/null)" = 3DSX
grep -q 'execute_vfpu_static<' "$tmp/asm"/support/steps_*.cpp
grep -q '^psprism_arm11_enter:' "$tmp/asm/guest.s"
grep -q '^\.word \.Lentry[0-9]*-\.$' "$tmp/asm/guest.s"
