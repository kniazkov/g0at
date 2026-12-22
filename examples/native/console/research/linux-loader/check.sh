#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.
set -euo pipefail

src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$src/../../../../.." && pwd)
if [[ $# == 0 ]]; then
    work=$(mktemp -d "${TMPDIR:-/tmp}/goat-linux-loader.XXXXXX")
    trap 'rm -rf -- "$work"' EXIT
elif [[ $# == 1 && ! -e $1 ]]; then
    mkdir -- "$1"
    work=$(cd -- "$1" && pwd)
else
    echo "usage: $0 [NEW_WORK_DIRECTORY]" >&2
    exit 2
fi
cd "$work"
# Do not let a caller's development loader settings mask the normal resolution rules.
unset LD_LIBRARY_PATH LD_PRELOAD LD_AUDIT
cc=${CC:-cc}
flags=(-std=c11 -O2 -Wall -Wextra -Werror -pedantic)
"$cc" --version | sed -n '1p'
"$cc" "${flags[@]}" -I"$root/include" "$src/probe.c" -pthread -ldl -o probe
version=$(./probe version)
printf '%s\n' "$version"

simple=(-fPIC -shared -nostdlib -Wl,-z,defs)
# The relaxed counter must remain atomic without importing a compiler runtime.
# AArch64 GCC/Clang can outline it to a helper that -nostdlib leaves unresolved.
ink_atomic=()
compiler_macros=$("$cc" -dM -E -x c - </dev/null)
if grep -q '^#define __aarch64__ ' <<<"$compiler_macros"; then
    ink_atomic=(-mno-outline-atomics)
fi
origin='-Wl,--enable-new-dtags,-rpath,$ORIGIN'
for kit in A B; do
    mkdir "$kit"
    marker=1
    [[ $kit == A ]] || marker=2
    kit_flags=("${flags[@]}" "-DMARKER=$marker")
    "$cc" "${kit_flags[@]}" "${simple[@]}" "${ink_atomic[@]}" -Wl,-soname,libink.so "$src/ink.c" -o "$kit/libink.so"
    "$cc" "${kit_flags[@]}" "${simple[@]}" -Wl,-soname,libbadge.so "$origin" \
        "$src/badge.c" -L"$kit" -link -o "$kit/libbadge.so"
    "$cc" "${kit_flags[@]}" "${simple[@]}" -I"$root/include" -Wl,-soname,libjournal.so "$origin" \
        "$src/journal.c" -L"$kit" -lbadge -Wl,-rpath-link,"$kit" -o "$kit/libjournal.so"
    "$cc" "${kit_flags[@]}" "${simple[@]}" -Wl,-soname,liblate.so "$src/late.c" -o "$kit/liblate.so"
    "$cc" "${kit_flags[@]}" -D_GNU_SOURCE -fPIC -shared -Wl,-z,defs,-soname,libextra.so \
        "$origin" "$src/extra.c" -ldl -o "$kit/libextra.so"
    # The smallest graph measures namespace slots without introducing libc/TLS.
    readelf -d "$kit/libink.so" >"$kit/ink-tags.txt"
    if grep -Fq '(NEEDED)' "$kit/ink-tags.txt"; then
        echo "unexpected runtime dependency in $kit/libink.so" >&2
        exit 1
    fi
    readelf -d "$kit/libjournal.so" "$kit/libbadge.so" "$kit/libink.so" >"$kit/tags.txt"
    grep -q 'Shared library: \[libbadge.so\]' "$kit/tags.txt"
    grep -q 'Shared library: \[libink.so\]' "$kit/tags.txt"
    grep -q 'Library runpath: \[\$ORIGIN\]' "$kit/tags.txt"
done
mkdir same broken
cp A/*.so same/
cp B/libjournal.so B/libbadge.so broken/
for library in A/*.so; do cmp "$library" "same/${library##*/}"; done

./probe control "$work/A/libjournal.so" "$work/B/libjournal.so" 1111,2112,1113
./probe control "$work/B/libjournal.so" "$work/A/libjournal.so" 2221,1222,2223
# Fresh OS processes are a portable name-isolation control, not a VM implementation.
[[ $(./probe single "$work/A/libjournal.so") == 1111 && $(./probe single "$work/B/libjournal.so") == 2221 ]]
if [[ $version == glibc* ]]; then
    ./probe reopen-control "$work/A/libjournal.so" 1111,1111
    ./probe reopen-isolated "$work/A/libjournal.so" 1111,1111
    ./probe isolated "$work/A/libjournal.so" "$work/B/libjournal.so" 1111,2221,1112
    ./probe isolated "$work/B/libjournal.so" "$work/A/libjournal.so" 2221,1111,2222
    ./probe isolated "$work/A/libjournal.so" "$work/same/libjournal.so" 1111,1111,1112
    ./probe missing "$work/A/libjournal.so" "$work/broken/libjournal.so"
    ./probe parallel "$work/A/libjournal.so" "$work/B/libjournal.so"
    ./probe extras "$work/A/libjournal.so" "$work/B/libjournal.so" \
        "$work/A/libextra.so" "$work/B/libextra.so" 1,2
    ./probe capacity "$work/A/libjournal.so"
    ./probe tls-capacity "$work/A/libextra.so"
    "$cc" "${flags[@]}" -fPIC -shared -ftls-model=initial-exec -Wl,-z,defs "$src/tls.c" -o tls.so
    ./probe tls-capacity "$work/tls.so"
    # Optional smoke check loading graphics objects only; no display or window initialization.
    if [[ -n ${GOAT_TEST_GRAPHICS_SO:-} && -n ${GOAT_TEST_GRAPHICS_SYMBOL:-} ]]; then
        ./probe graphics "$GOAT_TEST_GRAPHICS_SO" "$GOAT_TEST_GRAPHICS_SYMBOL"
    fi
elif [[ ${GOAT_TEST_LOADER:-} == musl ]]; then
    # The runner must select a real musl compiler/toolchain before using this assertion.
    ./probe reopen-control "$work/A/libjournal.so" 1111,1112
fi
