#!/bin/sh
set -eu
compiler=$1
gcc=$2
ld=$3
root=$4
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$gcc" -c "$root/tests/fixtures/native.S" -o "$tmp/test.o"
"$ld" -T "$root/tests/fixtures/linked.ld" "$tmp/test.o" -o "$tmp/test.elf"
"$compiler" verify "$tmp/test.elf" --backend arm64
if "$compiler" verify "$tmp/test.elf" --backend invalid-test-target >"$tmp/invalid-target.log" 2>&1; then
  echo "An unknown backend was accepted" >&2
  exit 1
fi
grep -q 'backend unavailable: invalid-test-target' "$tmp/invalid-target.log"
"$compiler" compile "$tmp/test.elf" -o "$tmp/native.app" --emit-asm "$tmp/asm" --dsym "$tmp/native.dSYM" --emit-map "$tmp/map.json" --report "$tmp/report.json"
app="$tmp/native.app/Contents"
xcrun dwarfdump --uuid "$tmp/native.dSYM" | awk '{print $2}' >"$tmp/debug.uuid"
test -s "$tmp/debug.uuid"
xcrun dwarfdump --uuid "$app/MacOS/native" | awk '{print $2}' | cmp - "$tmp/debug.uuid"
test "$("$app/MacOS/native")" = v0=42
test "$(stat -f %z "$app/Resources/guest.bin")" -lt 2048
"$compiler" compile "$tmp/test.elf" --backend cpp -o "$tmp/ref.cpp"
xcrun clang++ "$tmp/ref.cpp" -std=c++20 -O2 -I"$root/include" "$root/tests/native_runner.cpp" "$tmp/asm/guest.s" -o "$tmp/runner"
"${gcc%/*}/psp-nm" "$tmp/test.elf" | awk '$3 ~ /^(recomp_test|extras|twice|direct_slot|bench_test|indirect_test|integer_test|fp_test|vector_.*)$/ { print $1 }' >"$tmp/entries"
test "$(wc -l <"$tmp/entries")" -ge 50
"$tmp/runner" "$app/Resources/guest.bin" $("${gcc%/*}/psp-nm" "$tmp/test.elf" | awk '$3=="atomic_test" { print $1 }') $(cat "$tmp/entries")
if [ "${5:-}" = "--benchmark" ]; then
  xcrun clang++ -std=c++20 -O3 -I"$root/include" "$root/tests/native_benchmark.cpp" "$tmp/ref.cpp" "$tmp/asm/guest.s" -o "$tmp/bench"
  entry=$("${gcc%/*}/psp-nm" "$tmp/test.elf" | awk '$3=="bench_test" { print $1 }')
  for trial in 1 2 3; do
    for backend in cpp arm64; do
      echo "trial=$trial backend=$backend"
      /usr/bin/time -l "$tmp/bench" "$entry" "$backend" >"$tmp/$backend.out"
    done
    cmp "$tmp/cpp.out" "$tmp/arm64.out"
  done
fi
