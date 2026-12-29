#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -euo pipefail
goat="$(realpath "$1")"
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$2"
# The Linux and Windows jobs collect failed scenario streams and native.report.
work="$(mktemp -d "$2/scenario-native-println-XXXXXX")"
cp "$root"/test/data/native-println/*.goat "$work/"
compiler="$(command -v "${CC:-cc}")"
export CC="$compiler"
if [[ ${OS:-} == Windows_NT ]]; then export CC="$(cygpath -am "$compiler")"; fi
(
    cd "$work"
    current='generated println driver'
    fail() {
        local status=$1 line=$2 command=$3 file
        printf '[fail] %s, line %s (exit %s)\n%s\nRetained %s\n' \
            "$current" "$line" "$status" "$command" "$PWD" >&2
        for file in reference.stdout reference.stderr actual.stdout actual.stderr native.report; do
            if [[ -s "$file" ]]; then
                printf '%s\n' "--- $file" >&2
                head -c 2048 "$file" >&2
                printf '\n' >&2
            fi
        done
        exit "$status"
    }
    trap 'fail "$?" "$LINENO" "$BASH_COMMAND"' ERR
    "$goat" --print-c calc.goat > calc.c
    grep -q 'g_status = goat_native_println_int(g_context,' calc.c
    "$compiler" -std=c11 -O2 -Wall -Wextra -Werror -pedantic-errors -I"$root/include/goat" \
        -I"$root/include" -I"$root/test/src" calc.c "$root/test/src/native/println/driver.c" \
        -lm -o driver.exe
    ./driver.exe
    for name in calc order returned closed mixed rebound shadow chain cycle dead; do
        current="$name.goat (reference)"
        rm -f actual.stdout actual.stderr native.report
        "$goat" --native off --optimize none "$name.goat" >reference.stdout 2>reference.stderr
        mode=required
        bound=
        attempts=1
        succeeded=1
        case "$name" in
            calc) diff -u <(printf '16\n48\n') <(tr -d '\r' <reference.stdout) ;;
            chain|cycle|dead)
                "$goat" --print-c "$name.goat" > generated.c
                grep -q 'g_status = g_f2_i_(g_context,' generated.c
                if grep -Eq 'g_f[123]_r_' generated.c; then
                    fail 1 "$LINENO" 'Unexpected real specialization in generated.c'
                fi
                if [[ "$name" == dead ]]; then
                    bound=2
                    if grep -q 'g_f1_i_' generated.c; then
                        fail 1 "$LINENO" 'Unexpected dead specialization in generated.c'
                    fi
                else
                    bound=3
                    grep -q 'g_status = g_f1_i_(g_context,' generated.c
                    if [[ "$name" == cycle ]]; then
                        grep -q 'g_status = g_f3_i_(g_context,' generated.c
                    fi
                fi ;;
            closed) succeeded=0; test "$(cat reference.stderr)" = A ;;
            rebound|shadow) mode=auto; attempts=0; succeeded=0 ;;
        esac
        current="$name.goat (compile, native=$mode)"
        "$goat" --compile --native "$mode" "$name.goat"
        for input in "$name.goat" "$name.gbin"; do
            current="$input (native=$mode)"
            args=()
            if [[ "$input" == *.gbin ]]; then args=(--run); fi
            rm -f native.report
            "$goat" "${args[@]}" --native "$mode" --save-native native.report "$input" >actual.stdout 2>actual.stderr
            cmp reference.stdout actual.stdout
            cmp reference.stderr actual.stderr
            tr -d '\r' <native.report >report.txt
            if [[ -n "$bound" ]]; then grep -qx "bound=$bound" report.txt; fi
            grep -qx "attempts=$attempts" report.txt
            grep -qx "succeeded=$succeeded" report.txt
            grep -qx 'retries=0' report.txt
        done
    done
)
rm -rf -- "$work"
