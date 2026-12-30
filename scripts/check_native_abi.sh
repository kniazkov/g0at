#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -Eeuo pipefail
runtime_include="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../include/goat" && pwd)"
interpreter="${1:?goat executable required}"
output_dir="${2:?output directory required}"
repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
oom_thread_flags=()
if [[ ${OS:-} != Windows_NT ]]; then oom_thread_flags=(-pthread); fi
compiler_flags=("${@:3}")
mkdir -p "$output_dir"
passed=0
current='exported support headers match the public library'
printf 'Starting native ABI testing...\n'
trap 'printf "[fail] %s\nNative ABI testing done; total: %d, passed: %d, failed: 1\n" "$current" "$((passed+1))" "$passed"' ERR
ok() { printf '[ ok ] %s\n' "$current"; passed=$((passed+1)); }
compile() { "${CC:-gcc}" -I"$runtime_include" -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 -I"$repo_root/include" "${compiler_flags[@]}" "$@"; }
cp "$repo_root/test/data/functional/native_abi/program.goat" "$output_dir/module.goat"
"$interpreter" --save-c "$output_dir/module.goat"
diff -b --strip-trailing-cr "$repo_root/include/goat/native_services.def" "$output_dir/native_services.def"
diff -b --strip-trailing-cr "$repo_root/include/goat/native_abi.h" "$output_dir/native_abi.h"
diff -b --strip-trailing-cr "$repo_root/include/goat/native_runtime.h" "$output_dir/native_runtime.h"
if grep -Eq 'static inline|typedef struct|ABI declarations begin' "$output_dir/module.c"; then false; fi

diff -b --strip-trailing-cr "$repo_root/include/goat/native_types.h" "$output_dir/native_types.h"
diff -b --strip-trailing-cr "$repo_root/include/goat/native_strings.h" "$output_dir/native_strings.h"
diff -b --strip-trailing-cr "$repo_root/include/goat/native_shared.h" "$output_dir/native_shared.h"
ok
current='separately compiled host calls numeric adapters'
compile -c "$output_dir/module.c" -o "$output_dir/module.o"
compile "$repo_root/test/src/functional/native_abi/driver.c" "$output_dir/module.o" -lm -o "$output_dir/driver.exe"
"$output_dir/driver.exe"
ok
current='exported C compiles using only its companion headers'
"${CC:-gcc}" -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 "${compiler_flags[@]}" \
    -c "$output_dir/module.c" -o "$output_dir/standalone.o"
ok
current='shared native types cross separately compiled translation units by value'
cp "$repo_root/test/src/functional/native_types/callee.c" "$output_dir/types-callee.c"
compile -c "$output_dir/types-callee.c" -o "$output_dir/types-callee.o"
compile "$repo_root/test/src/functional/native_types/host.c" "$output_dir/types-callee.o" \
    -o "$output_dir/types.exe"
"$output_dir/types.exe"
ok
current='save-c preserves conflicting support headers'
mkdir -p "$output_dir/conflict"
cp "$output_dir/module.goat" "$output_dir/conflict/program.goat"
printf 'user-owned header\n' > "$output_dir/conflict/native_runtime.h"
cp "$output_dir/conflict/native_runtime.h" "$output_dir/conflict/original.h"
if "$interpreter" --save-c "$output_dir/conflict/program.goat" > "$output_dir/conflict/log" 2>&1; then false; fi
cmp "$output_dir/conflict/native_runtime.h" "$output_dir/conflict/original.h"
test ! -e "$output_dir/conflict/program.c"
ok
current='save-c preserves conflicting static libraries'
mkdir -p "$output_dir/archive-conflict"
cp "$output_dir/module.goat" "$output_dir/archive-conflict/program.goat"
printf 'user-owned archive\n' > "$output_dir/archive-conflict/libgoat_native.a"
cp "$output_dir/archive-conflict/libgoat_native.a" "$output_dir/archive-conflict/original.a"
if "$interpreter" --save-c "$output_dir/archive-conflict/program.goat" > "$output_dir/archive-conflict/log" 2>&1; then false; fi
cmp "$output_dir/archive-conflict/libgoat_native.a" "$output_dir/archive-conflict/original.a"
test ! -e "$output_dir/archive-conflict/program.c"
ok
current='empty module exposes an empty descriptor'
printf 'print(1);\n' > "$output_dir/empty.goat"
"$interpreter" --print-c "$output_dir/empty.goat" > "$output_dir/empty.c"
cat > "$output_dir/empty_driver.c" <<'C'
#include "goat/native_abi.h"
#include <assert.h>
int main(void) {
    const goat_native_module_v2_t *module=goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module && !module->entry_count && !module->entries);
    return 0;
}
C
compile "$output_dir/empty.c" "$output_dir/empty_driver.c" -lm -o "$output_dir/empty.exe"
"$output_dir/empty.exe"
ok
current='handwritten adapter links a precompiled vendor archive'
manual="$repo_root/test/src/functional/native_abi/manual"
compile -c "$manual/vendor.c" -o "$output_dir/vendor.o"
"${AR:-ar}" rcs "$output_dir/libvendor.a" "$output_dir/vendor.o"
compile -c "$manual/adapter.c" -o "$output_dir/adapter.o"
compile "$manual/host.c" "$output_dir/adapter.o" "$output_dir/libvendor.a" -o "$output_dir/manual.exe"
"$output_dir/manual.exe"
ok
current='lazy allocator lifetime, alignment and concurrent instances'
thread_flags=()
if [[ ${OS:-} != Windows_NT ]]; then thread_flags=(-pthread); fi
host_sources=("$repo_root/src/model/native_services.c" "$repo_root/lib/strings/unicode.c" "$repo_root/lib/memory/allocate.c" "$repo_root/lib/process/process_exit.c" "${oom_thread_flags[@]}")
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$repo_root/test/src/functional/native_allocator/driver.c" "${thread_flags[@]}" -o "$output_dir/allocator.exe"
"$output_dir/allocator.exe"
for mode in overflow corrupt; do
    if "$output_dir/allocator.exe" "$mode" > "$output_dir/$mode.log" 2>&1; then false; fi
    if [[ "$mode" == corrupt ]]; then
        grep -q 'Memory corruption detected' "$output_dir/$mode.log"
    else
        grep -q 'Allocation size overflow' "$output_dir/$mode.log"
    fi
done
"$output_dir/allocator.exe" report > "$output_dir/accounting.log" 2>&1
grep -q 'native_services.c' "$output_dir/accounting.log"
# Also cover the release accounting path under concurrent allocations.
compile -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$repo_root/test/src/functional/native_allocator/driver.c" "${thread_flags[@]}" -o "$output_dir/allocator-release.exe"
"$output_dir/allocator-release.exe"

ok
current='shared header and final release use original allocation through libgoat_native'
shared_driver="$repo_root/test/src/functional/native_shared/driver.c"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$shared_driver" \
    "$output_dir/libgoat_native.a" "${thread_flags[@]}" -o "$output_dir/shared-archive.exe"
"$output_dir/shared-archive.exe"
# Compile the exact implementation with the gate's sanitizer/target flags as well.
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$shared_driver" \
    "$repo_root/src/native/shared.c" "${thread_flags[@]}" -o "$output_dir/shared-source.exe"
"$output_dir/shared-source.exe"
ok
current='owner-aware string producers preserve raw results and exact original allocations'
owned_driver="$repo_root/test/src/functional/native_owned_strings/driver.c"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$owned_driver" \
    "$output_dir/libgoat_native.a" "${thread_flags[@]}" -lm -o "$output_dir/owned-strings-archive.exe"
"$output_dir/owned-strings-archive.exe"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" "$owned_driver" \
    "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
    "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm -o "$output_dir/owned-strings-source.exe"
"$output_dir/owned-strings-source.exe"
ok
current='nested calls share memory through success and stack-limit recovery'
sed 's/(void)g_context;/goat_native_allocate(g_context, 17);/' "$output_dir/module.c" > "$output_dir/instrumented.c"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" -I"$output_dir" "$repo_root/test/src/functional/native_allocator/context.c" -lm -o "$output_dir/context.exe"
"$output_dir/context.exe"
ok
current='numeric tags survive two native calls and the VM boundary'
numeric="$output_dir/tagged_numeric.goat"
cp "$repo_root/test/data/functional/native_abi/tagged_numeric.goat" "$numeric"
"$interpreter" --native off --optimize none "$numeric" > "$output_dir/numeric.vm"
printf 'true\n9007199254740995\ntrue\n5.0\n12\n' > "$output_dir/numeric.expected"
diff -b --strip-trailing-cr "$output_dir/numeric.expected" "$output_dir/numeric.vm"
"$interpreter" --native required --optimize all --save-native "$output_dir/numeric.report" "$numeric" > "$output_dir/numeric.native"
diff -b --strip-trailing-cr "$output_dir/numeric.vm" "$output_dir/numeric.native"
grep -q '^attempts=4' "$output_dir/numeric.report"
grep -q '^succeeded=4' "$output_dir/numeric.report"
grep -q '^retries=0' "$output_dir/numeric.report"
"$interpreter" --compile --native required --optimize all "$numeric"
"$interpreter" --run --native required --save-native "$output_dir/numeric.gbin.report" "${numeric%.goat}.gbin" > "$output_dir/numeric.gbin.out"
diff -b --strip-trailing-cr "$output_dir/numeric.vm" "$output_dir/numeric.gbin.out"
grep -q '^attempts=4' "$output_dir/numeric.gbin.report"
grep -q '^succeeded=4' "$output_dir/numeric.gbin.report"
grep -q '^retries=0' "$output_dir/numeric.gbin.report"
"$interpreter" --save-c "$numeric"
grep -q 'g_numeric_add(' "${numeric%.goat}.c"
grep -E 'uint32_t g_f5_i_[(].*int64_t' "${numeric%.goat}.c" >/dev/null
grep -E 'uint32_t g_f3_n_[(].*native_numeric_t' "${numeric%.goat}.c" >/dev/null
mkdir -p "$output_dir/numeric-module"
cp "$numeric" "$output_dir/numeric-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"tagged","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/numeric-module/tagged.gmod"
"$interpreter" --native required --save-native "$output_dir/numeric.module.report" "$output_dir/numeric-module/tagged.gmod" > "$output_dir/numeric.module.out"
diff -b --strip-trailing-cr "$output_dir/numeric.vm" "$output_dir/numeric.module.out"
grep -q '^succeeded=4' "$output_dir/numeric.module.report"
grep -q '^retries=0' "$output_dir/numeric.module.report"
ok
current='concrete observations alone do not grant a tagged internal call'
negative="$output_dir/tagged_unproven.goat"
sed '/^addTwo(Process.current()/d' "$numeric" > "$negative"
"$interpreter" --native auto --optimize all --save-native "$output_dir/numeric.unproven.report" "$negative" > "$output_dir/numeric.unproven.out"
diff -b --strip-trailing-cr "$output_dir/numeric.vm" "$output_dir/numeric.unproven.out"
grep -q '^succeeded=5' "$output_dir/numeric.unproven.report"
grep -q '^retries=0' "$output_dir/numeric.unproven.report"
"$interpreter" --save-c "$negative"
if grep -Eq 'Goat function: outer[(]|uint32_t g_f3_n_[(]' "${negative%.goat}.c"; then false; fi
ok
current='guarded native division preserves tags, effects and failures'
division="$output_dir/division.goat"
cp "$repo_root/test/data/functional/native_abi/division.goat" "$division"
"$interpreter" --native off --optimize none "$division" > "$output_dir/division.vm"
diff -b --strip-trailing-cr "$repo_root/test/data/functional/native_abi/division.expected" "$output_dir/division.vm"
"$interpreter" --native required --save-native "$output_dir/division.report" "$division" > "$output_dir/division.native"
diff -b --strip-trailing-cr "$output_dir/division.vm" "$output_dir/division.native"
division_report() {
    tr -d '\r' < "$1" | grep -qx 'bound=9'
    tr -d '\r' < "$1" | grep -qx 'attempts=19'
    tr -d '\r' < "$1" | grep -qx 'succeeded=15'
    tr -d '\r' < "$1" | grep -qx 'retries=0'
}
division_report "$output_dir/division.report"
"$interpreter" --native off --save-analysis "$output_dir/division.analysis" "$division" > "$output_dir/division.analysis.out"
diff -b --strip-trailing-cr "$output_dir/division.vm" "$output_dir/division.analysis.out"
grep -q 'c-expression (integer, integer) division = numeric' "$output_dir/division.analysis"
grep -q 'c-expression (integer, real) division = double' "$output_dir/division.analysis"
grep -q 'c-expression (integer) division = int64' "$output_dir/division.analysis"
"$interpreter" --save-c "$division"
grep -q 'g_numeric_div(' "${division%.goat}.c"
grep -q 'Goat function: ordered(' "${division%.goat}.c"
grep -q 'Goat function: taggedOuter(' "${division%.goat}.c"
# These flags include UBSan and x87 in the corresponding CI jobs.
compile "${division%.goat}.c" "$repo_root/test/src/functional/native_abi/division_driver.c" -lm -o "$output_dir/division.exe"
"$output_dir/division.exe"
"$interpreter" --compile --native required "$division"
mv "$division" "$output_dir/division.source.saved"
"$interpreter" --run --native required --cc goat-missing-compiler-for-test --save-native "$output_dir/division.gbin.report" "${division%.goat}.gbin" > "$output_dir/division.gbin.out"
diff -b --strip-trailing-cr "$output_dir/division.vm" "$output_dir/division.gbin.out"
division_report "$output_dir/division.gbin.report"
mkdir -p "$output_dir/division-module"
cp "$output_dir/division.source.saved" "$output_dir/division-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"division","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/division-module/division.gmod"
"$interpreter" --native required --save-native "$output_dir/division.module.report" "$output_dir/division-module/division.gmod" > "$output_dir/division.module.out"
diff -b --strip-trailing-cr "$output_dir/division.vm" "$output_dir/division.module.out"
division_report "$output_dir/division.module.report"
ok
current='native division preserves an unused exception and the nested native trace'
discarded="$output_dir/division_discarded.goat"
cp "$repo_root/test/data/functional/native_abi/division_discarded.goat" "$discarded"
"$interpreter" --native required --save-native "$output_dir/discarded.report" "$discarded" > "$output_dir/discarded.out"
printf '7\ntrue\n-77\n1\ntrue\n' > "$output_dir/discarded.expected"
diff -b --strip-trailing-cr "$output_dir/discarded.expected" "$output_dir/discarded.out"
grep -q '^attempts=4' "$output_dir/discarded.report"
grep -q '^succeeded=2' "$output_dir/discarded.report"
grep -q '^retries=0' "$output_dir/discarded.report"
uncaught="$output_dir/division_uncaught.goat"
cp "$repo_root/test/data/functional/native_abi/division_uncaught.goat" "$uncaught"
printf '%s\n' -17 3 -17 > "$output_dir/uncaught.expected"
"$interpreter" --compile --native required "$uncaught"
for mode in source persisted; do
    if [[ $mode == source ]]; then
        args=("$uncaught")
    else
        args=(--run "${uncaught%.goat}.gbin")
    fi
    status=0
    "$interpreter" --lang en --native required --save-native "$output_dir/uncaught.report" "${args[@]}" > "$output_dir/uncaught.out" 2> "$output_dir/uncaught.err" || status=$?
    test "$status" -eq 1
    diff -b --strip-trailing-cr "$output_dir/uncaught.expected" "$output_dir/uncaught.out"
    grep -q '^Uncaught exception: DIVISION_BY_ZERO' "$output_dir/uncaught.err"
    grep -Fq 'inner [native entry]' "$output_dir/uncaught.err"
    grep -Fq 'outer [native entry]' "$output_dir/uncaught.err"
    grep -q '^attempts=2' "$output_dir/uncaught.report"
    grep -q '^succeeded=1' "$output_dir/uncaught.report"
    grep -q '^retries=0' "$output_dir/uncaught.report"
done
ok
current='generated nullable results retain their concrete kinds under both ABIs'
nullable="$output_dir/nullable_results.goat"
cp "$repo_root/test/data/functional/native_abi/nullable_results.goat" "$nullable"
"$interpreter" --native off --optimize none "$nullable" > "$output_dir/nullable-results.vm"
"$interpreter" --native off --optimize none "$nullable" present > "$output_dir/nullable-results-present.vm"
"$interpreter" --native off --save-analysis "$output_dir/nullable-results.analysis" "$nullable" > "$output_dir/nullable-results.analysis.out"
diff -b --strip-trailing-cr "$output_dir/nullable-results.vm" "$output_dir/nullable-results.analysis.out"
for domain in integer real numeric boolean char string; do
    grep -q "nullable(${domain}) effects=.* c=supported" "$output_dir/nullable-results.analysis"
done
"$interpreter" --save-c "$nullable"
for wrapper in integer real numeric bool char string; do
    grep -q "native_nullable_${wrapper}_t" "${nullable%.goat}.c"
done
compile "${nullable%.goat}.c" "$repo_root/test/src/functional/native_abi/nullable_results_driver.c" "$output_dir/libgoat_native.a" -lm -o "$output_dir/nullable-results.exe"
"$output_dir/nullable-results.exe"
"$interpreter" --compile --native required "$nullable"
mkdir -p "$output_dir/nullable-results-module"
cp "$nullable" "$output_dir/nullable-results-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"nullableresults","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/nullable-results-module/program.gmod"
for mode in source persisted module; do
    args=("$nullable")
    if [[ $mode == persisted ]]; then
        args=(--run --cc goat-missing-compiler-for-test "${nullable%.goat}.gbin")
    elif [[ $mode == module ]]; then
        args=("$output_dir/nullable-results-module/program.gmod")
    fi
    for branch in absent present; do
        extra=()
        oracle="$output_dir/nullable-results.vm"
        if [[ $branch == present ]]; then
            extra=(present)
            oracle="$output_dir/nullable-results-present.vm"
        fi
        "$interpreter" --native required --save-native "$output_dir/nullable-results.report" "${args[@]}" "${extra[@]}" > "$output_dir/nullable-results.out"
        diff -b --strip-trailing-cr "$oracle" "$output_dir/nullable-results.out"
        tr -d '\r' < "$output_dir/nullable-results.report" | grep -qx 'attempts=24'
        tr -d '\r' < "$output_dir/nullable-results.report" | grep -qx 'succeeded=23'
        tr -d '\r' < "$output_dir/nullable-results.report" | grep -qx 'retries=0'
    done
done
ok
current='generated nullable parameters retain disjoint VM guards and nested payloads'
params="$output_dir/nullable_parameters.goat"
cp "$repo_root/test/data/functional/native_abi/nullable_parameters.goat" "$params"
"$interpreter" --native off --optimize none "$params" > "$output_dir/nullable-params.vm"
"$interpreter" --native off --optimize none "$params" present > "$output_dir/nullable-params-present.vm"
"$interpreter" --native off --save-analysis "$output_dir/nullable-params.analysis" "$params" > "$output_dir/nullable-params.analysis.out"
diff -b --strip-trailing-cr "$output_dir/nullable-params.vm" "$output_dir/nullable-params.analysis.out"
for domain in integer real numeric boolean char string; do
    grep -F "analyzed (nullable(${domain})) -> nullable(${domain})" "$output_dir/nullable-params.analysis" | grep -q 'c=supported'
done
"$interpreter" --save-c "$params"
for suffix in ni nr nn nb nc ns; do
    test "$(grep -c "^__attribute__.*g_f3_${suffix}_(" "${params%.goat}.c")" -eq 1
done
cp "${params%.goat}.c" "$output_dir/nullable-params-first.c"
"$interpreter" --save-c "$params"
cmp "$output_dir/nullable-params-first.c" "${params%.goat}.c"
compile "${params%.goat}.c" "$repo_root/test/src/functional/native_abi/nullable_parameters_driver.c" "$output_dir/libgoat_native.a" -lm -o "$output_dir/nullable-params.exe"
"$output_dir/nullable-params.exe"
"$interpreter" --compile --native required "$params"
mkdir -p "$output_dir/nullable-params-module"
cp "$params" "$output_dir/nullable-params-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"nullableparameters","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/nullable-params-module/program.gmod"
for mode in source persisted module; do
    args=("$params")
    if [[ $mode == persisted ]]; then
        args=(--run --cc goat-missing-compiler-for-test "${params%.goat}.gbin")
    elif [[ $mode == module ]]; then
        args=("$output_dir/nullable-params-module/program.gmod")
    fi
    for branch in absent present; do
        extra=()
        oracle="$output_dir/nullable-params.vm"
        attempts=35; succeeded=34
        if [[ $branch == present ]]; then
            extra=(present)
            oracle="$output_dir/nullable-params-present.vm"
            attempts=38; succeeded=37
        fi
        "$interpreter" --native required --save-native "$output_dir/nullable-params.report" "${args[@]}" "${extra[@]}" > "$output_dir/nullable-params.out"
        diff -b --strip-trailing-cr "$oracle" "$output_dir/nullable-params.out"
        tr -d '\r' < "$output_dir/nullable-params.report" | grep -qx "attempts=$attempts"
        tr -d '\r' < "$output_dir/nullable-params.report" | grep -qx "succeeded=$succeeded"
        tr -d '\r' < "$output_dir/nullable-params.report" | grep -qx 'retries=0'
    done
done
ok
current='generated nullable lexical storage preserves writes and whole-wrapper forwarding'
storage="$output_dir/nullable_storage.goat"
cp "$repo_root/test/data/functional/native_abi/nullable_storage.goat" "$storage"
"$interpreter" --native off --optimize none "$storage" > "$output_dir/nullable-storage.vm"
"$interpreter" --native off --optimize none "$storage" present > "$output_dir/nullable-storage-present.vm"
"$interpreter" --native off --save-analysis "$output_dir/nullable-storage.analysis" "$storage" > "$output_dir/nullable-storage.analysis.out"
diff -b --strip-trailing-cr "$output_dir/nullable-storage.vm" "$output_dir/nullable-storage.analysis.out"
for domain in int64 double numeric bool char string; do
    grep -q "c-storage=.*nullable:${domain}" "$output_dir/nullable-storage.analysis"
done
"$interpreter" --save-c "$storage"
for suffix in integer real numeric bool char; do
    grep -Eq "native_nullable_${suffix}_t g_l[0-9]+;" "${storage%.goat}.c"
done
# The repeated nullable string slot is now owned and hoisted at frame entry.
grep -Eq 'native_nullable_string_t g_l[0-9]+ = \{0\};' "${storage%.goat}.c"
grep -Eq 'goat_native_nullable_string_drop\(g_context, &g_l[0-9]+\)' "${storage%.goat}.c"
# This leaf copies the complete wrapper. Raw extraction from local storage belongs to narrowing.
if grep -Eq 'g_l[0-9]+\.(value|has_value)' "${storage%.goat}.c"; then false; fi
compile "${storage%.goat}.c" "$repo_root/test/src/functional/native_abi/nullable_storage_driver.c" "$output_dir/libgoat_native.a" -lm -o "$output_dir/nullable-storage.exe"
"$output_dir/nullable-storage.exe"
"$interpreter" --compile --native required "$storage"
mkdir -p "$output_dir/nullable-storage-module"
cp "$storage" "$output_dir/nullable-storage-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"nullablestorage","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/nullable-storage-module/program.gmod"
for mode in source persisted module; do
    args=("$storage")
    if [[ $mode == persisted ]]; then
        args=(--run --cc goat-missing-compiler-for-test "${storage%.goat}.gbin")
    elif [[ $mode == module ]]; then
        args=("$output_dir/nullable-storage-module/program.gmod")
    fi
    for branch in absent present; do
        extra=()
        oracle="$output_dir/nullable-storage.vm"
        attempts=41; succeeded=40
        if [[ $branch == present ]]; then
            extra=(present)
            oracle="$output_dir/nullable-storage-present.vm"
            attempts=42; succeeded=41
        fi
        "$interpreter" --native required --save-native "$output_dir/nullable-storage.report" "${args[@]}" "${extra[@]}" > "$output_dir/nullable-storage.out"
        diff -b --strip-trailing-cr "$oracle" "$output_dir/nullable-storage.out"
        tr -d '\r' < "$output_dir/nullable-storage.report" | grep -qx 'bound=16'
        tr -d '\r' < "$output_dir/nullable-storage.report" | grep -qx "attempts=$attempts"
        tr -d '\r' < "$output_dir/nullable-storage.report" | grep -qx "succeeded=$succeeded"
        tr -d '\r' < "$output_dir/nullable-storage.report" | grep -qx 'retries=0'
    done
done
ok
current='nullable scalar guards separate presence from path-proven payload extraction'
narrowing="$output_dir/nullable_narrowing.goat"
cp "$repo_root/test/data/functional/native_abi/nullable_narrowing.goat" "$narrowing"
"$interpreter" --native off --optimize none "$narrowing" > "$output_dir/nullable-narrowing.vm"
"$interpreter" --native off --optimize none "$narrowing" present > "$output_dir/nullable-narrowing-present.vm"
"$interpreter" --native off --save-analysis "$output_dir/nullable-narrowing.analysis" "$narrowing" > "$output_dir/nullable-narrowing.analysis.out"
diff -b --strip-trailing-cr "$output_dir/nullable-narrowing.vm" "$output_dir/nullable-narrowing.analysis.out"
for domain in int64 double numeric bool char string; do
    grep -q "c=supported .*c-storage=.*nullable:${domain}" "$output_dir/nullable-narrowing.analysis"
done
"$interpreter" --save-c "$narrowing"
# Only the unchanged repeat is eliminated; mutation requires a new presence check.
for function in g_f2_ni_ g_f4_nb_ g_f5_nc_; do
    count=$(awk -v f="$function" '/^__attribute__/ && index($0,f "(") { body=1 } body && /g_p0.has_value/ { count++ } body && /^}/ { body=0 } END { print count+0 }' "${narrowing%.goat}.c")
    test "$count" = 1
done
count=$(awk '/^__attribute__/ && /g_f13_ni_b_\(/ { body=1 } body && /g_p0.has_value/ { count++ } body && /^}/ { body=0 } END { print count+0 }' "${narrowing%.goat}.c")
test "$count" = 2
for suffix in integer real numeric bool char; do
    grep -Eq "native_nullable_${suffix}_t g_l[0-9]+;" "${narrowing%.goat}.c"
done
# The owning nullable slot must be safe before any conditional assignment.
grep -Eq 'native_nullable_string_t g_l[0-9]+ = \{0\};' "${narrowing%.goat}.c"
grep -Eq 'goat_native_nullable_string_drop\(g_context, &g_l[0-9]+\)' "${narrowing%.goat}.c"
grep -Eq 'g_l[0-9]+\.value\.value\.integer' "${narrowing%.goat}.c"
grep -Eq 'g_l[0-9]+\.value\.value\.real' "${narrowing%.goat}.c"
compile "${narrowing%.goat}.c" "$repo_root/test/src/functional/native_abi/nullable_narrowing_driver.c" "$output_dir/libgoat_native.a" -lm -o "$output_dir/nullable-narrowing.exe"
"$output_dir/nullable-narrowing.exe"
"$interpreter" --compile --native required "$narrowing"
mkdir -p "$output_dir/nullable-narrowing-module"
cp "$narrowing" "$output_dir/nullable-narrowing-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"nullablenarrowing","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/nullable-narrowing-module/program.gmod"
for mode in source persisted module; do
    args=("$narrowing")
    if [[ $mode == persisted ]]; then
        args=(--run --cc goat-missing-compiler-for-test "${narrowing%.goat}.gbin")
    elif [[ $mode == module ]]; then
        args=("$output_dir/nullable-narrowing-module/program.gmod")
    fi
    for branch in absent present; do
        extra=()
        oracle="$output_dir/nullable-narrowing.vm"
        attempts=41; succeeded=41
        if [[ $branch == present ]]; then
            extra=(present)
            oracle="$output_dir/nullable-narrowing-present.vm"
            attempts=44; succeeded=43
        fi
        "$interpreter" --native required --save-native "$output_dir/nullable-narrowing.report" "${args[@]}" "${extra[@]}" > "$output_dir/nullable-narrowing.out"
        diff -b --strip-trailing-cr "$oracle" "$output_dir/nullable-narrowing.out"
        tr -d '\r' < "$output_dir/nullable-narrowing.report" | grep -qx 'bound=19'
        tr -d '\r' < "$output_dir/nullable-narrowing.report" | grep -qx "attempts=$attempts"
        tr -d '\r' < "$output_dir/nullable-narrowing.report" | grep -qx "succeeded=$succeeded"
        tr -d '\r' < "$output_dir/nullable-narrowing.report" | grep -qx 'retries=0'
    done
done
ok
current='user-defined null equality cannot enter a scalar native body'
overload="$output_dir/nullable_overload.goat"
cp "$repo_root/test/data/functional/native_abi/nullable_overload.goat" "$overload"
"$interpreter" --native off --optimize none "$overload" present > "$output_dir/nullable-overload.vm"
"$interpreter" --native off --save-analysis "$output_dir/nullable-overload.analysis" "$overload" present > "$output_dir/nullable-overload.analysis.out"
diff -b --strip-trailing-cr "$output_dir/nullable-overload.vm" "$output_dir/nullable-overload.analysis.out"
"$interpreter" --save-c "$overload"
grep -q 'Goat function: scalar' "${overload%.goat}.c"
if grep -q 'Goat function: overloaded' "${overload%.goat}.c"; then false; fi
"$interpreter" --native required --save-native "$output_dir/nullable-overload.report" "$overload" present > "$output_dir/nullable-overload.out"
diff -b --strip-trailing-cr "$output_dir/nullable-overload.vm" "$output_dir/nullable-overload.out"
printf '7\ntrue\n1\n' > "$output_dir/nullable-overload.expected"
diff -b --strip-trailing-cr "$output_dir/nullable-overload.expected" "$output_dir/nullable-overload.out"
tr -d '\r' < "$output_dir/nullable-overload.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/nullable-overload.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/nullable-overload.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/nullable-overload.report" | grep -qx 'retries=0'
ok
current='native ownership reports distinguish borrowed, unique, shared and unknown paths without changing execution'
ownership="$output_dir/string_ownership.goat"
cp "$repo_root/test/data/functional/native_abi/string_ownership.goat" "$ownership"
"$interpreter" --native off --optimize none "$ownership" > "$output_dir/string-ownership.vm"
"$interpreter" --native off --optimize none "$ownership" present > "$output_dir/string-ownership-present.vm"
"$interpreter" --native off --save-analysis "$output_dir/string-ownership.analysis" "$ownership" > "$output_dir/string-ownership.analysis.out"
diff -b --strip-trailing-cr "$output_dir/string-ownership.vm" "$output_dir/string-ownership.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/string-ownership-repeat.analysis" "$ownership" > "$output_dir/string-ownership-repeat.out"
cmp "$output_dir/string-ownership.analysis" "$output_dir/string-ownership-repeat.analysis"
# Generated bodies use the owned string APIs, not direct shared-header operations.
"$interpreter" --print-c "$ownership" > "$output_dir/string-ownership.c.txt"
if grep -Eq 'goat_native_shared_|native_shared_t' "$output_dir/string-ownership.c.txt"; then
    echo 'Generated code bypassed owner-aware string APIs' >&2
    exit 1
fi
# Check precise points rather than just observing that each word appears somewhere.
for fact in \
    'write:s@1.13:borrowed/parameter' 'write:a@1.23:exclusive/allocation' \
    'write:b@1.35:shared/allocation' 'read:a@1.59:may-share/allocation' \
    'read:a@2.63:exclusive/allocation' 'read:a@3.56:exclusive/allocation' \
    'write:a@4.22:borrowed/parameter' 'write:a@5.24:exclusive/allocation' \
    'write:a@6.21:exclusive-or-empty/allocation' 'read:a@7.67:unknown/unknown' \
    'write:b@8.41:unknown/unknown' 'read:a@8.60:unknown/unknown' \
    'write:a@9.20:no-storage/absent' 'read:a@11.51:unknown/unknown' \
    'write:a@12.26:no-storage/absent' 'read:a@12.68:no-storage/absent' \
    'expr@13.39:borrowed/allocation' 'write:b@13.33:shared/allocation' 'read:a@13.53:shared/allocation' \
    'write:a@14.11:borrowed/parameter' 'write:b@14.11:borrowed/parameter'; do
    grep -Fq "$fact" "$output_dir/string-ownership.analysis"
done
for branch in absent present; do
    extra=()
    oracle="$output_dir/string-ownership.vm"
    if [[ $branch == present ]]; then
        extra=(present)
        oracle="$output_dir/string-ownership-present.vm"
    fi
    "$interpreter" --native required --save-native "$output_dir/string-ownership.report" "$ownership" "${extra[@]}" > "$output_dir/string-ownership.out"
    diff -b --strip-trailing-cr "$oracle" "$output_dir/string-ownership.out"
    tr -d '\r' < "$output_dir/string-ownership.report" | grep -qx 'bound=14'
    tr -d '\r' < "$output_dir/string-ownership.report" | grep -qx 'attempts=13'
    tr -d '\r' < "$output_dir/string-ownership.report" | grep -qx 'succeeded=13'
    tr -d '\r' < "$output_dir/string-ownership.report" | grep -qx 'retries=0'
done
escape="$output_dir/string_ownership_escape.goat"
cp "$repo_root/test/data/functional/native_abi/string_ownership_escape.goat" "$escape"
"$interpreter" --native off --optimize none "$escape" > "$output_dir/string-ownership-escape.vm"
"$interpreter" --native off --save-analysis "$output_dir/string-ownership-escape.analysis" "$escape" > "$output_dir/string-ownership-escape.out"
diff -b --strip-trailing-cr "$output_dir/string-ownership-escape.vm" "$output_dir/string-ownership-escape.out"
grep -Eq '1\.15: function-summary .*c-ownership=unknown' "$output_dir/string-ownership-escape.analysis"
# Known construction retains rather than escapes; captured cells above remain unknown.
grep -Fq 'read:a@2.54:shared/allocation' "$output_dir/string-ownership-escape.analysis"
grep -Fq 'read:a@3.59:shared/allocation' "$output_dir/string-ownership-escape.analysis"
ok
current='flat composite ownership proves aliases without admitting composite C bodies'
# Known p and constant i=0 are now independent slot proofs; truly dynamic indices are tested below.
composite="$output_dir/composite_ownership.goat"
cp "$repo_root/test/data/functional/native_abi/composite_ownership.goat" "$composite"
"$interpreter" --native off --optimize none "$composite" > "$output_dir/composite-ownership.vm"
"$interpreter" --native off --save-analysis "$output_dir/composite-ownership.analysis" "$composite" > "$output_dir/composite-ownership.analysis.out"
diff -b --strip-trailing-cr "$output_dir/composite-ownership.vm" "$output_dir/composite-ownership.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/composite-ownership-repeat.analysis" "$composite" > "$output_dir/composite-ownership-repeat.out"
cmp "$output_dir/composite-ownership.analysis" "$output_dir/composite-ownership-repeat.analysis"
for fact in \
    'write:a@1.21:exclusive/allocation' 'write:b@1.33:shared/allocation' \
    'write:b@1.46:no-storage/absent' 'read:a@1.60:may-share/allocation' \
    'write:a@2.22:exclusive/allocation' 'write:b@2.39:shared/allocation' \
    'write:b@2.52:no-storage/absent' 'read:a@2.66:may-share/allocation' \
    'write:a@3.21:exclusive/allocation' 'write:b@3.33:shared/allocation' \
    'write:b@3.46:no-storage/absent' 'read:a@3.60:may-share/allocation' \
    'write:a@4.14:borrowed/parameter' 'write:b@4.22:borrowed/parameter' \
    'read:a@5.56:exclusive/allocation' 'read:a@6.72:exclusive/allocation' \
    'read:a@7.61:unknown/unknown' 'write:arr@8.38:exclusive/allocation' \
    'read:a@8.57:shared/allocation' 'write:obj@9.30:exclusive/allocation' \
    'read:a@9.56:shared/allocation' 'read:a@10.57:exclusive/allocation' \
    'write:a@11.25:exclusive/allocation' 'write:a@12.26:exclusive/allocation' \
    'expr@14.58:unknown/unknown' 'read:a@14.76:unknown/unknown' \
    'read:a@15.58:exclusive/allocation' 'read:a@18.57:unknown/unknown' \
    'write:b@19.31:unknown/unknown' 'read:a@19.50:unknown/unknown'; do
    grep -Fq "$fact" "$output_dir/composite-ownership.analysis"
done
grep -Eq '17\.14: function-summary .*c-ownership=unknown' "$output_dir/composite-ownership.analysis"
# A bytearray formal shares the existing canonical object key without acquiring a new native contract.
grep -Eq '4\.14: function-summary analyzed \(array\).*c=unsupported.*borrowed/parameter' "$output_dir/composite-ownership.analysis"
grep -Eq '4\.14: function-summary analyzed \(object\).*c=unsupported.*borrowed/parameter' "$output_dir/composite-ownership.analysis"
"$interpreter" --save-c "$composite"
grep -q 'Goat function: control' "${composite%.goat}.c"
test "$(grep -c 'Goat function:' "${composite%.goat}.c")" = 1
"$interpreter" --native required --save-native "$output_dir/composite-ownership.report" "$composite" > "$output_dir/composite-ownership.out"
diff -b --strip-trailing-cr "$output_dir/composite-ownership.vm" "$output_dir/composite-ownership.out"
tr -d '\r' < "$output_dir/composite-ownership.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/composite-ownership.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/composite-ownership.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/composite-ownership.report" | grep -qx 'retries=0'
ok
current='constructor retention captures evaluated identities and releases unreachable alias paths'
retained="$output_dir/retained_ownership.goat"
cp "$repo_root/test/data/functional/native_abi/retained_ownership.goat" "$retained"
"$interpreter" --native off --optimize none "$retained" > "$output_dir/retained-ownership.vm"
"$interpreter" --native off --save-analysis "$output_dir/retained-ownership.analysis" "$retained" > "$output_dir/retained-ownership.analysis.out"
diff -b --strip-trailing-cr "$output_dir/retained-ownership.vm" "$output_dir/retained-ownership.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/retained-ownership-repeat.analysis" "$retained" > "$output_dir/retained-ownership-repeat.out"
cmp "$output_dir/retained-ownership.analysis" "$output_dir/retained-ownership-repeat.analysis"
# Evaluation order: two slots retain different allocation sites even after rebinding a.
for fact in \
    'retain:element:0@1.58:shared/allocation:source@1.30' 'write:c@1.73:shared/allocation' \
    'read:a@2.71:shared/allocation' 'read:a@3.77:exclusive/allocation' \
    'retain:element:0@4.41:shared/allocation:source@4.28' \
    'retain:element:1@4.40:shared/allocation:source@4.46' \
    'retain:field:p@5.45:shared/allocation:source@5.26' 'read:a@5.56:shared/allocation' \
    'retain:element:0@6.43:shared/allocation:source@6.27' \
    'retain:element:0@6.42:exclusive/allocation:source@6.42' 'read:a@6.54:shared/allocation' \
    'retain:element:0@7.43:shared/allocation:source@7.30' \
    'retain:element:1@7.45:shared/allocation:source@7.30' 'read:a@7.55:shared/allocation' \
    'read:a@8.51:exclusive/allocation' 'read:a@11.61:unknown/unknown' \
    'read:a@12.74:may-share/allocation'; do
    grep -Fq "$fact" "$output_dir/retained-ownership.analysis"
done
grep -Eq '10\.14: function-summary .*c-ownership=unknown' "$output_dir/retained-ownership.analysis"
grep -Eq '13\.17: function-summary .*c-ownership=unknown' "$output_dir/retained-ownership.analysis"
"$interpreter" --save-c "$retained"
grep -q 'Goat function: control' "${retained%.goat}.c"
test "$(grep -c 'Goat function:' "${retained%.goat}.c")" = 1
"$interpreter" --native required --save-native "$output_dir/retained-ownership.report" "$retained" > "$output_dir/retained-ownership.out"
diff -b --strip-trailing-cr "$output_dir/retained-ownership.vm" "$output_dir/retained-ownership.out"
tr -d '\r' < "$output_dir/retained-ownership.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/retained-ownership.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/retained-ownership.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/retained-ownership.report" | grep -qx 'retries=0'
ok
current='slot ownership transfers retain the evaluated receiver and key across RHS effects'
slots="$output_dir/slot_ownership.goat"
cp "$repo_root/test/data/functional/native_abi/slot_ownership.goat" "$slots"
"$interpreter" --native off --optimize none "$slots" > "$output_dir/slot-ownership.vm"
"$interpreter" --native off --save-analysis "$output_dir/slot-ownership.analysis" "$slots" > "$output_dir/slot-ownership.analysis.out"
diff -b --strip-trailing-cr "$output_dir/slot-ownership.vm" "$output_dir/slot-ownership.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/slot-ownership-repeat.analysis" "$slots" > "$output_dir/slot-ownership-repeat.out"
cmp "$output_dir/slot-ownership.analysis" "$output_dir/slot-ownership-repeat.analysis"
# Assert receiver and value origins independently: rebinding must not retarget the write.
for fact in \
    'slot-read:element:0@1.64:shared/allocation:source@1.32:receiver@1.54' \
    'slot-write:element:0@1.71:shared/allocation:source@1.42:receiver@1.54' \
    'write:r@1.58:shared/allocation' 'read:a@1.86:shared/allocation' 'read:a@1.124:exclusive/allocation' \
    'slot-read:field:p@2.74:shared/allocation:source@2.32:receiver@2.57' \
    'slot-write:field:p@2.83:shared/allocation:source@2.42:receiver@2.57' \
    'write:q@2.68:shared/allocation' 'read:a@2.100:shared/allocation' 'read:a@2.138:exclusive/allocation' \
    'slot-write:element:0@3.57:shared/allocation:source@3.39:receiver@3.51' \
    'slot-write:element:1@3.74:shared/allocation:source@3.39:receiver@3.51' \
    'read:a@3.72:shared/allocation' 'read:a@3.112:exclusive/allocation' \
    'slot-write:element:0@4.61:shared/allocation:source@4.35:receiver@4.47' \
    'slot-write:element:0@5.67:shared/allocation:source@5.79:receiver@5.49' \
    'slot-read:element:0@6.55:exclusive/allocation:source@6.50:receiver@6.49' \
    'slot-write:element:0@6.55:shared/allocation:source@6.37:receiver@6.50' \
    'read:a@6.74:exclusive/allocation' 'read:a@7.71:unknown/unknown' \
    'read:a@8.75:unknown/unknown' 'read:a@9.86:unknown/unknown' \
    'read:a@17.112:unknown/unknown' 'read:a@18.95:unknown/unknown' \
    'read:a@22.63:shared/allocation' 'read:a@22.76:exclusive/allocation' \
    'slot-write:element:0@23.35:shared/allocation:source@23.28:receiver@23.28' \
    'read:a@23.72:shared/allocation' 'write:r@24.51:shared/allocation' \
    'slot-write:element:0@24.64:no-storage/absent:source=unknown:receiver@24.47' \
    'read:a@24.90:exclusive/allocation'; do
    grep -Fq "$fact" "$output_dir/slot-ownership.analysis"
done
for position in '11\.14' '12\.17' '19\.16' '20\.17'; do
    grep -Eq "$position: function-summary .*c-ownership=unknown" "$output_dir/slot-ownership.analysis"
done
# Truly dynamic/prototype/overloaded receivers must not acquire a proved slot write.
if grep -Eq 'slot-write:[^@]*@(7|11|12|17|18|19|20)\.' "$output_dir/slot-ownership.analysis"; then
    echo 'Unproved dynamic or escaped slot gained a write proof' >&2
    exit 1
fi
"$interpreter" --save-c "$slots"
grep -q 'Goat function: control' "${slots%.goat}.c"
test "$(grep -c 'Goat function:' "${slots%.goat}.c")" = 1
"$interpreter" --native required --save-native "$output_dir/slot-ownership.report" "$slots" > "$output_dir/slot-ownership.out"
diff -b --strip-trailing-cr "$output_dir/slot-ownership.vm" "$output_dir/slot-ownership.out"
tr -d '\r' < "$output_dir/slot-ownership.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/slot-ownership.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/slot-ownership.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/slot-ownership.report" | grep -qx 'retries=0'
ok
current='local cycle graph witnesses survive root loss and uncertainty'
cycles="$output_dir/local_cycles.goat"
cp "$repo_root/test/data/functional/native_abi/local_cycles.goat" "$cycles"
"$interpreter" --native off --optimize none "$cycles" > "$output_dir/local-cycles.vm"
"$interpreter" --native off --save-analysis "$output_dir/local-cycles.analysis" "$cycles" > "$output_dir/local-cycles.analysis.out"
diff -b --strip-trailing-cr "$output_dir/local-cycles.vm" "$output_dir/local-cycles.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/local-cycles-repeat.analysis" "$cycles" > "$output_dir/local-cycles-repeat.out"
cmp "$output_dir/local-cycles.analysis" "$output_dir/local-cycles-repeat.analysis"
# These are graph snapshots, not a cumulative allocation bound or C admission.
for witness in \
    '1\.17:.*observed:cyclic=2:retained=2' \
    '2\.17:.*observed:cyclic=1:retained=1' \
    '3\.16:.*observed:cyclic=2:retained=4' \
    '4\.15:.*observed:cyclic=0:retained=0' \
    '5\.14:.*observed:cyclic=1:retained=1' \
    '6\.17:.*unknown:cyclic=0:retained=0' \
    '7\.17:.*unknown:cyclic=1:retained=1' \
    '8\.21:.*unknown:cyclic=1:retained=1' \
    '13\.19:.*observed:cyclic=1:retained=1' \
    '17\.16:.*observed:cyclic=2:retained=2'; do
    grep -Eq "$witness" "$output_dir/local-cycles.analysis"
done
"$interpreter" --save-c "$cycles"
grep -q 'Goat function: control' "${cycles%.goat}.c"
test "$(grep -c 'Goat function:' "${cycles%.goat}.c")" = 1
"$interpreter" --native required --save-native "$output_dir/local-cycles.report" "$cycles" > "$output_dir/local-cycles.out"
diff -b --strip-trailing-cr "$output_dir/local-cycles.vm" "$output_dir/local-cycles.out"
tr -d '\r' < "$output_dir/local-cycles.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/local-cycles.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/local-cycles.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/local-cycles.report" | grep -qx 'retries=0'
ok
current='symbolic bounds count independent activations and private literal loops'
symbolic="$output_dir/symbolic_cycles.goat"
cp "$repo_root/test/data/functional/native_abi/symbolic_cycles.goat" "$symbolic"
"$interpreter" --native off --optimize none "$symbolic" > "$output_dir/symbolic.vm"
"$interpreter" --native off --save-analysis "$output_dir/symbolic.analysis" "$symbolic" > "$output_dir/symbolic.analysis.out"
diff -b --strip-trailing-cr "$output_dir/symbolic.vm" "$output_dir/symbolic.analysis.out"
"$interpreter" --native off --save-analysis "$output_dir/symbolic-repeat.analysis" "$symbolic" > "$output_dir/symbolic-repeat.out"
cmp "$output_dir/symbolic.analysis" "$output_dir/symbolic-repeat.analysis"
for bound in \
    '1\.17:.*c-local-cycles=observed:cyclic=2:retained=2 c-cycle-symbolic=upper:2' \
    '2\.16:.*c-local-cycles=observed:cyclic=2:retained=4 c-cycle-symbolic=upper:4' \
    '3\.13:.*c-cycle-symbolic=upper:4' \
    '4\.13:.*c-cycle-symbolic=upper:6' \
    '5\.14:.*c-cycle-symbolic=upper:8' \
    '6\.14:.*c-cycle-symbolic=unknown' \
    '7\.17:.*c-cycle-symbolic=unknown' \
    '9\.15:.*c-cycle-symbolic=unknown' \
    '10\.14:.*c-cycle-symbolic=unknown' \
    '11\.13:.*c-cycle-symbolic=unknown' \
    '13\.22:.*c-cycle-symbolic=unknown'; do
    grep -Eq "symbolic_cycles\.goat, $bound" "$output_dir/symbolic.analysis"
done
# All recursive specializations with retention risk must remain unknown.
if grep -Eq 'symbolic_cycles\.goat, 7\.17:.*c-cycle-symbolic=upper:' "$output_dir/symbolic.analysis"; then
    echo 'Recursive retention risk acquired a finite bound' >&2
    exit 1
fi
grep -Eq 'symbolic_cycles\.goat, 12\.14: function-summary .*c=supported' "$output_dir/symbolic.analysis"
"$interpreter" --save-c "$symbolic"
grep -q 'Goat function: scalar' "${symbolic%.goat}.c"
test "$(grep -c 'Goat function:' "${symbolic%.goat}.c")" = 1
"$interpreter" --native required --save-native "$output_dir/symbolic.report" "$symbolic" > "$output_dir/symbolic.out"
diff -b --strip-trailing-cr "$output_dir/symbolic.vm" "$output_dir/symbolic.out"
tr -d '\r' < "$output_dir/symbolic.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/symbolic.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/symbolic.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/symbolic.report" | grep -qx 'retries=0'
ok
current='generated acyclic string frames clean up private owners before publishing results'
owned_lowering="$output_dir/owned_string_lowering.goat"
cp "$repo_root/test/data/functional/native_abi/owned_string_lowering.goat" "$owned_lowering"
"$interpreter" --save-c "$owned_lowering"
grep -q 'native_string_t g_p0' "${owned_lowering%.goat}.c"
grep -q 'goat_native_owned_string_concat(' "${owned_lowering%.goat}.c"
grep -q 'goat_native_owned_string_substring(' "${owned_lowering%.goat}.c"
grep -q 'g_nullable_string_replace_outer(' "${owned_lowering%.goat}.c"
grep -q 'g_string_move_outer(' "${owned_lowering%.goat}.c"
grep -q 'g_string_acquire_outer(' "${owned_lowering%.goat}.c"
grep -q 'g_nullable_string_move_from_outer(' "${owned_lowering%.goat}.c"
grep -q 'g_nullable_string_acquire_from_outer(' "${owned_lowering%.goat}.c"
grep -q 'g_cleanup:;' "${owned_lowering%.goat}.c"
grep -q 'goat_native_string_drop(' "${owned_lowering%.goat}.c"
grep -q 'goat_native_nullable_string_drop(' "${owned_lowering%.goat}.c"
grep -q 'g_string_replace_outer(' "${owned_lowering%.goat}.c"
grep -q 'if (g_status == GOAT_NATIVE_OK) \*g_out = g_result;' "${owned_lowering%.goat}.c"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
    "${owned_lowering%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_lowering_driver.c" \
    "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
    "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm -o "$output_dir/owned-lowering.exe"
"$output_dir/owned-lowering.exe"
# The physical stack-distance guard is incompatible with ASan's fake stack.
# Keep the full adapter gate above; additionally instrument the complete typed
# body/producer/host ownership path with ASan/UBSan/LSan on Linux.
if [[ $(uname -s) == Linux && ${#compiler_flags[@]} -eq 0 ]]; then
    compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
        "${owned_lowering%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_lowering_driver.c" \
        "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
        "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm \
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
        -o "$output_dir/owned-lowering-asan.exe"
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
        "$output_dir/owned-lowering-asan.exe" --typed-only
fi
"$interpreter" --compile --native required --optimize all "$owned_lowering"
mkdir -p "$output_dir/owned-lowering-module"
cp "$owned_lowering" "$output_dir/owned-lowering-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"ownedstrings","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/owned-lowering-module/program.gmod"
for mode in absent present; do
    extra=()
    if [[ "$mode" == present ]]; then extra=(present); fi
    "$interpreter" --native off --optimize none "$owned_lowering" "${extra[@]}" > "$output_dir/owned-$mode.vm"
    if [[ "$mode" == present ]]; then
        printf 'bc\nword\nbc\nleftright\nborrowed\nword\nxy\nab\nhello:new\nmn\nform!\nb\n2\nb\n5\ntrue\n' > "$output_dir/owned-$mode.expected"
    else
        printf 'bc\nmissing\nother\nleftright\nborrowed\nnull\nnull\na\nhello:new\nmn\nform\nb\n2\nax\n5\ntrue\n' > "$output_dir/owned-$mode.expected"
    fi
    diff -b --strip-trailing-cr "$output_dir/owned-$mode.expected" "$output_dir/owned-$mode.vm"
    for kind in source gbin module; do
        case "$kind" in
            source) args=("$owned_lowering");;
            gbin) args=("--run" "${owned_lowering%.goat}.gbin");;
            module) args=("$output_dir/owned-lowering-module/program.gmod");;
        esac
        report="$output_dir/owned-$mode-$kind.report"
        "$interpreter" --native required --save-native "$report" "${args[@]}" "${extra[@]}" > "$output_dir/owned-$mode-$kind.out"
        diff -b --strip-trailing-cr "$output_dir/owned-$mode.vm" "$output_dir/owned-$mode-$kind.out"
        tr -d '\r' < "$report" | grep -qx 'bound=17'
        tr -d '\r' < "$report" | grep -qx 'attempts=16'
        tr -d '\r' < "$report" | grep -qx 'succeeded=15'
        tr -d '\r' < "$report" | grep -qx 'retries=0'
    done
done
ok
current='generated loop slots reuse pinned references and clean up on stop or failure'
owned_loops="$output_dir/owned_string_loops.goat"
cp "$repo_root/test/data/functional/native_abi/owned_string_loops.goat" "$owned_loops"
"$interpreter" --save-c "$owned_loops"
test "$(grep -c 'Goat function:' "${owned_loops%.goat}.c")" = 7
test "$(grep -c 'g_cleanup:;' "${owned_loops%.goat}.c")" = 7
# The two real switch labels must form ordinary C conditions. In particular,
# Clang -Werror rejects a second pair of parentheses around equality.
test "$(grep -Ec 'if \(g_t[0-9]+ == g_t[0-9]+\) goto g_switch_[0-9]+_case_[0-9]+;' "${owned_loops%.goat}.c")" = 2
if [[ $(uname -s) == Linux ]] && command -v clang >/dev/null 2>&1; then
    clang -std=c11 -Wall -Wextra -Werror -pedantic-errors -I"$runtime_include" \
        -I"$repo_root/include" -fsyntax-only "${owned_loops%.goat}.c"
fi
for function in g_f3_s_i_ g_f4_s_i_ g_f5_s_i_b_ g_f6_s_i_i_ g_f7_s_i_i_; do
    # Verify the proven loop body itself, not an unrelated acyclic callee.
    sed -n "/^__attribute__((noinline)).* $function(/,/^}/p" "${owned_loops%.goat}.c" > "$output_dir/loop-body.c"
    grep -q 'g_cleanup:;' "$output_dir/loop-body.c"
    grep -q 'g_status = goat_native_poll_stop(g_context);' "$output_dir/loop-body.c"
    grep -q 'g_string_move_replace_outer(' "$output_dir/loop-body.c" ||
        grep -q 'g_nullable_string_move_replace_outer(' "$output_dir/loop-body.c"
done
grep -q 'g_string_acquire_replace_outer(' "${owned_loops%.goat}.c"
grep -q 'g_nullable_string_acquire_replace_outer(' "${owned_loops%.goat}.c"
grep -q 'g_nullable_string_move_replace_from_outer(' "${owned_loops%.goat}.c"
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
    "${owned_loops%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_loops_driver.c" \
    "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
    "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm -o "$output_dir/owned-loops.exe"
"$output_dir/owned-loops.exe"
if [[ $(uname -s) == Linux && ${#compiler_flags[@]} -eq 0 ]]; then
    compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
        "${owned_loops%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_loops_driver.c" \
        "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
        "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm \
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
        -o "$output_dir/owned-loops-asan.exe"
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
        "$output_dir/owned-loops-asan.exe" --typed-only
fi
"$interpreter" --compile --native required --optimize all "$owned_loops"
mkdir -p "$output_dir/owned-loops-module"
cp "$owned_loops" "$output_dir/owned-loops-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"ownedloops","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/owned-loops-module/program.gmod"
for mode in absent present; do
    extra=()
    if [[ "$mode" == present ]]; then extra=(present); fi
    "$interpreter" --native off --optimize none "$owned_loops" "${extra[@]}" > "$output_dir/loops-$mode.vm"
    if [[ "$mode" == present ]]; then
        printf 'ax\nax\nax\nax\nax\nax\na\n1\ntrue\n' > "$output_dir/loops-$mode.expected"
    else
        printf 'ax\nax\nax\nax\nnull\nnull\na\n1\ntrue\n' > "$output_dir/loops-$mode.expected"
    fi
    diff -b --strip-trailing-cr "$output_dir/loops-$mode.expected" "$output_dir/loops-$mode.vm"
    for kind in source gbin module; do
        case "$kind" in
            source) args=("$owned_loops");;
            gbin) args=(--run --cc goat-missing-compiler-for-test "${owned_loops%.goat}.gbin");;
            module) args=("$output_dir/owned-loops-module/program.gmod");;
        esac
        report="$output_dir/loops-$mode-$kind.report"
        "$interpreter" --native required --save-native "$report" "${args[@]}" "${extra[@]}" > "$output_dir/loops-$mode-$kind.out"
        diff -b --strip-trailing-cr "$output_dir/loops-$mode.vm" "$output_dir/loops-$mode-$kind.out"
        tr -d '\r' < "$report" | grep -qx 'bound=7'
        tr -d '\r' < "$report" | grep -qx 'attempts=9'
        tr -d '\r' < "$report" | grep -qx 'succeeded=8'
        tr -d '\r' < "$report" | grep -qx 'retries=0'
    done
done
ok
current='full-expression cleanup releases consumed and discarded owners before later callbacks'
owned_expressions="$output_dir/owned_string_expressions.goat"
cp "$repo_root/test/data/functional/native_abi/owned_string_expressions.goat" "$owned_expressions"
"$interpreter" --save-c "$owned_expressions"
test "$(grep -c 'Goat function:' "${owned_expressions%.goat}.c")" = 7
test "$(grep -c 'g_cleanup:;' "${owned_expressions%.goat}.c")" = 7
# The driver observes exact references and frees during output callbacks.
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
    "${owned_expressions%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_expressions_driver.c" \
    "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
    "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm -o "$output_dir/owned-expressions.exe"
"$output_dir/owned-expressions.exe"
if [[ $(uname -s) == Linux && ${#compiler_flags[@]} -eq 0 ]]; then
    compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
        "${owned_expressions%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_expressions_driver.c" \
        "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
        "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm \
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
        -o "$output_dir/owned-expressions-asan.exe"
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
        "$output_dir/owned-expressions-asan.exe" --typed-only
fi
"$interpreter" --compile --native required --optimize all "$owned_expressions"
mkdir -p "$output_dir/owned-expressions-module"
cp "$owned_expressions" "$output_dir/owned-expressions-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"ownedexpressions","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/owned-expressions-module/program.gmod"
for mode in absent present; do
    extra=()
    if [[ "$mode" == present ]]; then extra=(present); fi
    "$interpreter" --native off --optimize none "$owned_expressions" "${extra[@]}" > "$output_dir/expressions-$mode.vm"
    if [[ "$mode" == present ]]; then
        printf '10\n20\nbc\n4\n30\nabcd\n40\nab\n50\nab\n60\n70\nabcd\n80\n2\n80\ntrue\n' > "$output_dir/expressions-$mode.expected"
    else
        printf '10\n20\nbc\n4\n30\nabcd\n40\nab\n50\nab\n60\n71\ncdab\n80\n2\n80\ntrue\n' > "$output_dir/expressions-$mode.expected"
    fi
    diff -b --strip-trailing-cr "$output_dir/expressions-$mode.expected" "$output_dir/expressions-$mode.vm"
    for kind in source gbin module; do
        case "$kind" in
            source) args=("$owned_expressions");;
            gbin) args=(--run --cc goat-missing-compiler-for-test "${owned_expressions%.goat}.gbin");;
            module) args=("$output_dir/owned-expressions-module/program.gmod");;
        esac
        report="$output_dir/expressions-$mode-$kind.report"
        "$interpreter" --native required --save-native "$report" "${args[@]}" "${extra[@]}" > "$output_dir/expressions-$mode-$kind.out"
        diff -b --strip-trailing-cr "$output_dir/expressions-$mode.vm" "$output_dir/expressions-$mode-$kind.out"
        tr -d '\r' < "$report" | grep -qx 'bound=7'
        tr -d '\r' < "$report" | grep -qx 'attempts=7'
        tr -d '\r' < "$report" | grep -qx 'succeeded=6'
        tr -d '\r' < "$report" | grep -qx 'retries=0'
    done
done
ok
current='owning controlling expressions release before branch, label transition and poll'
owned_control="$output_dir/owned_string_control.goat"
cp "$repo_root/test/data/functional/native_abi/owned_string_control.goat" "$owned_control"
"$interpreter" --save-c "$owned_control"
test "$(grep -c 'Goat function:' "${owned_control%.goat}.c")" = 5
test "$(grep -c 'g_cleanup:;' "${owned_control%.goat}.c")" = 5
compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
    "${owned_control%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_control_driver.c" \
    "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
    "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm -o "$output_dir/owned-control.exe"
"$output_dir/owned-control.exe"
if [[ $(uname -s) == Linux && ${#compiler_flags[@]} -eq 0 ]]; then
    compile -DMEMORY_DEBUG -I"$repo_root" -I"$repo_root/src" "${host_sources[@]}" \
        "${owned_control%.goat}.c" "$repo_root/test/src/functional/native_abi/owned_string_control_driver.c" \
        "$repo_root/src/native/shared.c" "$repo_root/src/native/strings.c" "$repo_root/src/native/str.c" \
        "$repo_root/lib/numbers/number_format.c" "${thread_flags[@]}" -lm \
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
        -o "$output_dir/owned-control-asan.exe"
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
        "$output_dir/owned-control-asan.exe" --typed-only
fi
"$interpreter" --compile --native required --optimize all "$owned_control"
mkdir -p "$output_dir/owned-control-module"
cp "$owned_control" "$output_dir/owned-control-module/main.goat"
printf '%s\n' '{"formatVersion":1,"name":"ownedcontrol","version":"1","main":"main.goat","native":{"mode":"required"}}' > "$output_dir/owned-control-module/program.gmod"
printf '10\n0\n11\n9\n20\n30\n31\n40\n51\n52\na?\n20\n30\n32\n40\n50\n52\na?\n60\n60\n60\n60\n70\n70\n70\n70\n80\n80\n80\n80\n0\n80\n-1\n90\n91\n0\n' > "$output_dir/control.expected"
"$interpreter" --native off --optimize none "$owned_control" > "$output_dir/control.vm"
diff -b --strip-trailing-cr "$output_dir/control.expected" "$output_dir/control.vm"
# The pre-existing substring adapter maps invalid ranges to a terminal resource
# error after entry, not a replay into the VM's catchable INVALID_ARGUMENT.
{ cat "$output_dir/control.expected"; printf '90\nINVALID_ARGUMENT\n'; } > "$output_dir/control-error-vm.expected"
{ cat "$output_dir/control.expected"; printf '90\n'; } > "$output_dir/control-error-native.expected"
"$interpreter" --lang en --native off --optimize none "$owned_control" failure > "$output_dir/control-error.vm"
diff -b --strip-trailing-cr "$output_dir/control-error-vm.expected" "$output_dir/control-error.vm"
for kind in source gbin module; do
    case "$kind" in
        source) args=("$owned_control");;
        gbin) args=(--run --cc goat-missing-compiler-for-test "${owned_control%.goat}.gbin");;
        module) args=("$output_dir/owned-control-module/program.gmod");;
    esac
    report="$output_dir/control-$kind.report"
    "$interpreter" --native required --save-native "$report" "${args[@]}" > "$output_dir/control-$kind.out"
    diff -b --strip-trailing-cr "$output_dir/control.vm" "$output_dir/control-$kind.out"
    tr -d '\r' < "$report" | grep -qx 'bound=5'
    tr -d '\r' < "$report" | grep -qx 'attempts=7'
    tr -d '\r' < "$report" | grep -qx 'succeeded=7'
    tr -d '\r' < "$report" | grep -qx 'retries=0'
    report="$output_dir/control-error-$kind.report"
    status=0
    "$interpreter" --lang en --native required --save-native "$report" "${args[@]}" failure > "$output_dir/control-error-$kind.out" 2> "$output_dir/control-error-$kind.err" || status=$?
    test "$status" -ne 0
    diff -b --strip-trailing-cr "$output_dir/control-error-native.expected" "$output_dir/control-error-$kind.out"
    grep -Fq 'VM replay is forbidden' "$output_dir/control-error-$kind.err"
    tr -d '\r' < "$report" | grep -qx 'bound=5'
    tr -d '\r' < "$report" | grep -qx 'attempts=8'
    tr -d '\r' < "$report" | grep -qx 'succeeded=7'
    tr -d '\r' < "$report" | grep -qx 'retries=0'
done
ok
current='owning frame slot bound preserves previous native eligibility'
large_frame="$output_dir/large_frame.goat"
{
    printf 'const large = func('
    for ((i=0; i<65; ++i)); do
        if ((i)); then printf ','; fi
        printf 'p%d' "$i"
    done
    printf ') { return p0; };\nprintln(large('
    for ((i=0; i<65; ++i)); do
        if ((i)); then printf ','; fi
        printf '"x"'
    done
    printf '));\n'
} > "$large_frame"
"$interpreter" --save-c "$large_frame"
test "$(grep -c 'Goat function:' "${large_frame%.goat}.c")" = 1
grep -q 'g_string_acquire_outer(g_context, g_p0, g_out);' "${large_frame%.goat}.c"
if grep -q 'g_cleanup:;' "${large_frame%.goat}.c"; then
    echo 'Frame above the existing slot bound must preserve the old arena lowering' >&2
    exit 1
fi
"$interpreter" --native off --optimize none "$large_frame" > "$output_dir/large-frame.vm"
"$interpreter" --native required --save-native "$output_dir/large-frame.report" "$large_frame" > "$output_dir/large-frame.native"
diff -b --strip-trailing-cr "$output_dir/large-frame.vm" "$output_dir/large-frame.native"
tr -d '\r' < "$output_dir/large-frame.report" | grep -qx 'bound=1'
tr -d '\r' < "$output_dir/large-frame.report" | grep -qx 'attempts=1'
tr -d '\r' < "$output_dir/large-frame.report" | grep -qx 'succeeded=1'
tr -d '\r' < "$output_dir/large-frame.report" | grep -qx 'retries=0'
ok
current='six nullable wrappers leave absent fields unread'
compile -DGOAT_NATIVE_BUILD "$repo_root/test/src/functional/native_call/provider.c" \
    "$repo_root/test/src/functional/native_call/nullable_driver.c" \
    -o "$output_dir/nullable.exe"
"$output_dir/nullable.exe"
ok
current='module nullable wrappers preserve concrete wire tags'
compile "$repo_root/test/src/functional/native_abi/module_nullable_adapter.c" \
    "$repo_root/test/src/functional/native_abi/module_nullable_driver.c" \
    -o "$output_dir/module-nullable.exe"
"$output_dir/module-nullable.exe"
ok
printf 'Native ABI testing done; total: %d, passed: %d, failed: 0\n' "$passed" "$passed"
