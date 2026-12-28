#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$src/../../../../.." && pwd)
runner=$1
delivery_args=()
if [[ ${3:-} == delivery-only ]]; then delivery_args=(delivery-only); fi
work=$(mktemp -d "$2/elf-namespace.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
cc=${CC:-cc}
macros=$(printf '#include <features.h>\n' | "$cc" -dM -E -x c -)
if ! grep -q '^#define __GLIBC__ ' <<<"$macros"; then
    "$runner" "$root/docs/module-format-v1/vectors/empty.gbin"
    exit
fi
atomic=()
if grep -q '^#define __aarch64__ ' <<<"$macros"; then atomic=(-mno-outline-atomics); fi
for kit in A B system; do
    mkdir "$work/$kit"
    marker=1
    [[ $kit != B ]] || marker=2
    dir="$work/$kit"
    flags=(-std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared "-DMARKER=$marker")
    "$cc" "${flags[@]}" -nostdlib "${atomic[@]}" -Wl,-z,defs,-soname,libink.so "$src/ink.c" -o "$dir/libink.so"
    "$cc" "${flags[@]}" -nostdlib -Wl,-z,defs,-soname,libbadge.so '-Wl,-rpath,$ORIGIN' "$src/badge.c" -L"$dir" -link -o "$dir/libbadge.so"
    hashstyle=gnu
    [[ $kit != B ]] || hashstyle=sysv
    [[ $kit != system ]] || hashstyle=both
    for name in libjournal.so libextra.so; do
        extra=(-nostdlib)
        if [[ $kit == system ]]; then
            extra=("$root/test/src/functional/module_extension_sentinel.c" "$root/test/src/component/module_namespace_math.c" -lm);
        fi
        "$cc" "${flags[@]}" "${extra[@]}" -DGOAT_TEST_IFUNC "-Wl,--hash-style=$hashstyle" -I"$root/include" "-Wl,-z,defs,-soname,$name" '-Wl,-rpath,$ORIGIN' "$src/journal.c" -L"$dir" -lbadge -Wl,-rpath-link,"$dir" -o "$dir/$name"
    done
done
for mode in {1..6}; do
    mkdir "$work/bad-$mode"
    "$cc" -std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared -nostdlib       -DMARKER=1 "-DGOAT_TEST_BAD_CONTRACT=$mode" -I"$root/include"       -Wl,-z,defs,-soname,libjournal.so '-Wl,-rpath,$ORIGIN' "$src/journal.c"       -L"$work/A" -lbadge -Wl,-rpath-link,"$work/A" -o "$work/bad-$mode/libjournal.so"
done
mkdir "$work/bad-7"
"$cc" -std=c11 -O2 -fPIC -shared -nostdlib -DMARKER=1 "${atomic[@]}"   -Wl,-z,defs,-soname,libmissing.so "$src/ink.c" -o "$work/bad-7/libmissing.so"
"$cc" -std=c11 -O2 -fPIC -shared -nostdlib -DMARKER=1   -Wl,-z,defs,-soname,libbadge.so '-Wl,-rpath,$ORIGIN' "$src/badge.c"   -L"$work/bad-7" -lmissing -o "$work/bad-7/libbadge.so"
for mode in {1..5}; do
    mkdir "$work/state-$mode"
    for name in libjournal.so libextra.so; do
        "$cc" -std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared -nostdlib "${atomic[@]}"           "-DSTATE_MODE=$mode" -I"$root/include" "-Wl,-z,defs,-soname,$name"           "$root/test/src/component/module_extension_state_fixture.c" -o "$work/state-$mode/$name"
    done
done
mkdir "$work/extract"
export GOAT_EXTENSION_SENTINEL="$work/loaded"
# This ambient B search path would defeat ordinary RUNPATH-based dlopen of A.
# The production loader must still bind A to exact preloaded private paths.
LD_LIBRARY_PATH="$work/B" "$runner" "$work/A" "$work/B" "$work/system" "$work/extract" \
    "$root/docs/module-format-v1/vectors/empty.bytecode.bin" "$root/docs/module-format-v1/schema-source.json" "$work" "${delivery_args[@]}"
if (( ${#delivery_args[@]} )); then
    test ! -e "$GOAT_EXTENSION_SENTINEL"
else
    test -f "$GOAT_EXTENSION_SENTINEL"
fi
test -z "$(ls -A "$work/extract")"
