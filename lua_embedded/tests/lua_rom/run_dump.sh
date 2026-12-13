#!/bin/sh
set -eu
test_dir=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root=$(CDPATH= cd -- "$test_dir/../../.." && pwd)
host=${1:-"$root/../dalua"}
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
core='lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable ltm lundump lvm lzio lauxlib lrom'
for file in $core; do
    gcc -std=gnu11 -g -O1 -DLUA_32BITS -DLUA_USE_APICHECK -I"$host" -c "$host/$file.c" -o "$build/$file.o"
done
gcc -std=gnu11 -g -O1 -I"$host" -c "$host/checksum/fletcher32.c" -o "$build/fletcher32.o"
gcc -std=gnu11 -g -O1 -DLUA_32BITS -I"$host" "$test_dir/dump.c" "$build/"*.o -lm -o "$build/dump"
"$build/dump"
