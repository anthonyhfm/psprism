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

# Exercise the generated machine code as well as the assembler and linker
# when QEMU is available. The bare-metal fixture uses no console firmware.
if command -v qemu-system-arm >/dev/null 2>&1; then
    "$DEVKITARM/bin/arm-none-eabi-g++" -std=gnu++20 -march=armv6k \
        -mfloat-abi=hard -mtune=mpcore -O2 -ffunction-sections -fdata-sections \
        -I"$root/refract/startup" -I"$root/include" -specs=nosys.specs \
        -nostartfiles -Wl,--gc-sections -Wl,-Ttext=0x10000 \
        "$root/tests/fixtures/arm11_boot.S" "$root/tests/fixtures/arm11_runner.cpp" \
        "$tmp/asm/guest.s" "$tmp"/asm/support/steps_*.cpp \
        "$root/refract/startup/arm11.cpp" "$root/refract/src/host/n3ds/equal.S" \
        -lm -o "$tmp/arm11.elf"
    qemu-system-arm -M versatilepb -cpu arm1176 -m 128M -nographic \
        -audio none -semihosting-config enable=on,target=native -kernel "$tmp/arm11.elf"
fi
