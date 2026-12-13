#!/bin/sh
set -eu
test_dir=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root=$(CDPATH= cd -- "$test_dir/../../.." && pwd)
lua="$root/riot/build/pkg/lua"
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
core='lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable ltm lundump lvm lzio lauxlib lbaselib lstrlib'
for file in $core; do
    gcc -std=gnu11 -g -O1 -DLUA_EMBEDDED -DLUA_USE_APICHECK -D'lua_assert(x)=assert(x)' -include assert.h -I"$lua" -c "$lua/$file.c" -o "$build/$file.o"
done
# Reuse RIOT's checksum implementation without importing unrelated RIOT headers.
ln -s "$root/riot/sys/include/checksum" "$build/checksum"
ln -s "$root/riot/sys/include/unaligned.h" "$build/unaligned.h"
gcc -std=gnu11 -g -O1 -I"$build" -c "$root/riot/sys/checksum/fletcher32.c" -o "$build/fletcher32.o"
# The fixture uses native host layouts; the production ARM build verifies the ABI.
gcc -std=gnu11 -g -O1 -DLUA_EMBEDDED -D'_Static_assert(x,y)=' -I"$lua" -I"$build" -c "$lua/lrom.c" -o "$build/lrom.o"
gcc -std=gnu11 -g -O1 -DLUA_EMBEDDED -I"$lua" -I"$build" "$test_dir/runtime.c" "$build/"*.o -lm -o "$build/runtime"
"$build/runtime"
