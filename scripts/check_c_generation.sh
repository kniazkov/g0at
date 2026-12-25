#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -euo pipefail
runtime_include="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../include/goat" && pwd)"
unit_binary="${1:?unit_testing executable required}"
output_dir="${2:?output directory required}"
repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
mkdir -p "$output_dir"
printf 'Starting C generation testing...\n'
if "$unit_binary" --emit-c-tests "$output_dir/generated.c" &&
   "${CC:-gcc}" -I"$runtime_include" -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 \
       "${@:3}" "$output_dir/generated.c" -lm -o "$output_dir/generated.exe"; then
    printf '[ ok ] compile generated functions\n'
else
    printf '[fail] compile generated functions\nC generation testing done; total: 1, passed: 0, failed: 1\n'
    exit 1
fi
if "$output_dir/generated.exe"; then
    printf '[ ok ] execute generated functions\n'
else
    result=$?
    printf '[fail] execute generated functions (fixture exit: %s)\n' "$result"
    printf 'C generation testing done; total: 2, passed: 1, failed: 1\n'
    exit 1
fi

# Generate the ownership helpers through the compiler (not a handwritten destroy).
# Compile the exact shared runtime implementation with the same sanitizer/target flags.
thread_flags=()
if [[ ${OS:-} != Windows_NT ]]; then thread_flags=(-pthread); fi
if "$unit_binary" --emit-owned-payload-tests "$output_dir/generated_destroy.h" &&
   "${CC:-gcc}" -I"$runtime_include" -I"$repo_root/include" -I"$repo_root" -I"$repo_root/src" -I"$output_dir" \
       -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 -DMEMORY_DEBUG "${@:3}" \
       "$repo_root/test/src/functional/native_destroy/driver.c" \
       "$repo_root/src/native/shared.c" "$repo_root/src/model/native_services.c" \
       "$repo_root/lib/strings/unicode.c" "$repo_root/lib/memory/allocate.c" \
       "$repo_root/lib/process/process_exit.c" "${thread_flags[@]}" -o "$output_dir/destroy.exe"; then
    printf '[ ok ] compile generated payload lifetime helpers\n'
else
    printf '[fail] compile generated payload lifetime helpers\nC generation testing done; total: 3, passed: 2, failed: 1\n'
    exit 1
fi
if "$output_dir/destroy.exe"; then
    printf '[ ok ] execute generated shared/exclusive lifetimes and byte-retention guards\nC generation testing done; total: 4, passed: 4, failed: 0\n'
else
    result=$?
    printf '[fail] execute generated payload lifetime helpers (fixture exit: %s)\n' "$result"
    printf 'C generation testing done; total: 4, passed: 3, failed: 1\n'
    exit 1
fi
