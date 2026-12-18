#!/bin/sh
# Run the same guest object in a native ARM64 bundle and a PSP homebrew PRX.
set -eu
compiler=$1
gcc=$2
ld=$3
root=$4
tmp=$(mktemp -d)
pid=
cleanup() {
  if [ -n "$pid" ]; then
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
export PATH="${gcc%/*}:$PATH"
"$gcc" -c "$root/tests/fixtures/native_vector.S" -o "$tmp/guest.o"
"$ld" -T "$root/tests/fixtures/linked.ld" "$tmp/guest.o" -o "$tmp/vector.elf"
"$compiler" compile "$tmp/vector.elf" -o "$tmp/Vector.app"
result=$("$tmp/Vector.app/Contents/MacOS/vector")
test "$result" = v0=42
if ! command -v PPSSPPSDL >/dev/null 2>&1; then
  echo "PPSSPPSDL unavailable, skipping independent vector check"
  exit 0
fi
cp "$root/tests/fixtures/native_vector.c" "$tmp/main.c"
cat >"$tmp/Makefile" <<'MAKE'
PSPSDK = $(shell psp-config --pspsdk-path)
TARGET = native_vector
OBJS = main.o guest.o
BUILD_PRX = 1
EXTRA_TARGETS = EBOOT.PBP
include $(PSPSDK)/lib/build.mak
MAKE
make -C "$tmp"
PPSSPPSDL -d -i --windowed --log="$tmp/ppsspp.log" "$tmp/EBOOT.PBP" >"$tmp/console" 2>&1 &
pid=$!
attempt=0
while [ "$attempt" -lt 100 ]; do
  if grep -Eq "PSPRISM_VECTOR_RESULT=${result#v0=}([^0-9]|$)" "$tmp/ppsspp.log" "$tmp/console" 2>/dev/null; then
    echo "PPSSPP and ARM64 agree on $result"
    exit 0
  fi
  kill -0 "$pid" 2>/dev/null || break
  sleep 0.1
  attempt=$((attempt + 1))
done
tail -20 "$tmp/console" "$tmp/ppsspp.log" >&2
exit 1
