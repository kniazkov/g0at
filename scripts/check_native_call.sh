#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -Eeuo pipefail
trap 'printf "[fail] native CALL line %d (exit %d)\n%s\n" "$LINENO" "$?" "$BASH_COMMAND" >&2' ERR
interpreter="$(realpath "${1:?goat executable required}")"
tests="$(realpath "${2:?unit test executable required}")"
mkdir -p "${3:?output directory required}"
output_dir="$(realpath "$3")"
repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
compiler="$(command -v "${CC:-gcc}")"
compiler_env="$compiler"
marker_env="$output_dir/unloaded.txt"
ext=so
shared=(-shared -fPIC)
if [[ ${OS:-} == Windows_NT ]]; then
    ext=dll
    shared=(-shared -Wl,--exclude-all-symbols)
    compiler_env="$(cygpath -am "$compiler")"
    marker_env="$(cygpath -am "$marker_env")"
fi
"$compiler" -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 -I"$repo_root/include" \
    "${shared[@]}" -DGOAT_NATIVE_BUILD "$repo_root/test/src/functional/native_call/provider.c" \
    -o "$output_dir/provider.$ext"
cp "$repo_root/test/data/functional/native_call/program.goat" "$output_dir/program.goat"
cat "$repo_root/test/data/module-native-values/trace.goat" >> "$output_dir/program.goat"
CC="$compiler_env" "$interpreter" --save-library "$output_dir/program.goat"
GOAT_CALL_UNLOAD="$marker_env" "$tests" --native-call-tests "$output_dir/provider.$ext" "$output_dir/program.$ext" "$output_dir/unloaded.txt"
bash "$repo_root/scripts/check_native_println.sh" "$interpreter" "$output_dir"

# The root has no native specialization. Its worker belongs to a required-native
# dependency, and the internal child call must select that actual entry module.
cold_dir="$output_dir/cold-module"
mkdir -p "$cold_dir"
cat > "$cold_dir/dep.gmod" <<'JSON'
{"formatVersion":1,"name":"colddep","version":"1","main":"dep.goat","native":{"mode":"required"}}
JSON
cat > "$cold_dir/dep.goat" <<'GOAT'
external worker=func(x){return x+1;};worker(1);
GOAT
cat > "$cold_dir/root.gmod" <<'JSON'
{"formatVersion":1,"name":"coldapp","version":"1","main":"root.goat","native":{"mode":"off"}}
JSON
cat > "$cold_dir/root.goat" <<'GOAT'
external worker=(import "colddep@1").worker;external local=func(x){return x+2;};
GOAT
"$interpreter" build "$cold_dir/dep.gmod" --module-dir "$cold_dir/modules" --native required --cc "$compiler_env"
"$interpreter" build "$cold_dir/root.gmod" --module-dir "$cold_dir/modules" --native off
"$tests" --cold-module-first-call-tests "$cold_dir/modules/coldapp/1.gbin" "$cold_dir/modules"

# A cold filename is compiled at admission using the selected native mode,
# without replacing the child process or falling back to the parent streams.
cat > "$cold_dir/file.goat" <<'GOAT'
external f=func(x){return x+1;};f(1);println(f(Process.current().arguments[0]));
GOAT
CC="$compiler_env" "$tests" --cold-file-native-tests "$cold_dir/file.goat"

# Real generated cyclic payloads are dispatched by the interpreter's actual
# legacy and module outer contexts. Both normal and exception outcomes must
# release exactly the original blocks in one bulk cleanup.
"$tests" --emit-owned-payload-tests "$output_dir/generated_destroy.h"
"$compiler" -std=c11 -Wall -Wextra -Werror -pedantic-errors -O2 -I"$repo_root/include" \
    -I"$output_dir" "${shared[@]}" -DGOAT_NATIVE_BUILD \
    "$repo_root/test/src/functional/native_cycle_cleanup/provider.c" \
    "$repo_root/src/native/shared.c" -o "$output_dir/cycle-provider.$ext"
"$tests" --native-cycle-cleanup-tests "$output_dir/cycle-provider.$ext"
cat > "$output_dir/cycle-oracle.goat" <<'GOAT'
const makeCycle=func(n){
    var a=[null];var b=[a];a[0]=b;
    if(n==1)return 1/(n-1);
    return 42;
};
println(makeCycle(0));
try{println(makeCycle(1));}catch(e){if(e==Exceptions.DIVISION_BY_ZERO)println(77);}
GOAT
"$interpreter" --native off --optimize none "$output_dir/cycle-oracle.goat" > "$output_dir/cycle-oracle.out"
printf '42\n77\n' > "$output_dir/cycle-oracle.expected"
diff -b --strip-trailing-cr "$output_dir/cycle-oracle.expected" "$output_dir/cycle-oracle.out"
# Unsupported ordinary composite lowering must still omit the function.
"$interpreter" --save-c "$output_dir/cycle-oracle.goat"
if grep -q 'Goat function: makeCycle' "$output_dir/cycle-oracle.c"; then
    echo 'Unsupported cyclic composite escaped native admission' >&2
    exit 1
fi
