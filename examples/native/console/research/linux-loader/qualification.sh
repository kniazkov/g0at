#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$src/../../../../.." && pwd)
runner=$1
work=$(mktemp -d "$2/elf-qualification.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
cc=${CC:-cc}
macros=$(printf '#include <features.h>\n' | "$cc" -dM -E -x c -)
arch=x86_64
atomic=()
if grep -q '^#define __aarch64__ ' <<<"$macros"; then
    arch=aarch64
    atomic=(-mno-outline-atomics)
elif grep -q '^#define __i386__ ' <<<"$macros"; then
    arch=x86
fi
runtime=musl
if grep -q '^#define __GLIBC__ ' <<<"$macros"; then runtime=glibc; fi
export GOAT_EXTENSION_SENTINEL="$work/loaded"
for kit in A B; do
    mkdir "$work/$kit"
    marker=1
    [[ $kit == A ]] || marker=2
    dir="$work/$kit"
    flags=(-std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared "-DMARKER=$marker")
    "$cc" "${flags[@]}" -nostdlib "${atomic[@]}" -Wl,-z,defs,-soname,libink.so "$src/ink.c" -o "$dir/libink.so"
    "$cc" "${flags[@]}" -nostdlib -Wl,-z,defs,-soname,libbadge.so '-Wl,-rpath,$ORIGIN' "$src/badge.c" -L"$dir" -link -o "$dir/libbadge.so"
    "$cc" "${flags[@]}" -I"$root/include" -Wl,-z,defs,-soname,libjournal.so '-Wl,-rpath,$ORIGIN' "$src/journal.c" "$root/test/src/functional/module_extension_sentinel.c" -L"$dir" -lbadge -Wl,-rpath-link,"$dir" -o "$dir/libjournal.so"
    "$runner" "$dir" "$arch" "$runtime" "$root/docs/module-format-v1/vectors/empty.bytecode.bin"
done
mkdir "$work/same"
cp "$work/A/"*.so "$work/same/"
"$runner" "$work/same" "$arch" "$runtime" "$root/docs/module-format-v1/vectors/empty.bytecode.bin"
test ! -e "$GOAT_EXTENSION_SENTINEL"
