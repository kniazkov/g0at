#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
set -euo pipefail
goat="$(realpath "$1")"
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$2"
work="$(mktemp -d "$2/println-XXXXXX")"
trap 'rm -rf -- "$work"' EXIT
cp "$root"/test/data/native-println/*.goat "$work/"
compiler="$(command -v "${CC:-cc}")"
export CC="$compiler"
if [[ ${OS:-} == Windows_NT ]]; then export CC="$(cygpath -am "$compiler")"; fi
(
    cd "$work"
    "$goat" --print-c calc.goat > calc.c
    grep -q 'g_status = goat_native_println_int(g_context,' calc.c
    "$compiler" -std=c11 -O2 -Wall -Wextra -Werror -pedantic-errors -I"$root/include/goat" \
        -I"$root/include" -I"$root/test/src" calc.c "$root/test/src/native/println/driver.c" \
        -lm -o driver.exe
    ./driver.exe
    for name in calc order returned closed mixed rebound shadow chain cycle dead; do
        "$goat" --native off --optimize none "$name.goat" >reference.out 2>reference.err
        mode=required
        bound=
        attempts=1
        succeeded=1
        case "$name" in
            calc) diff -u <(printf '16\n48\n') <(tr -d '\r' <reference.out) ;;
            chain|cycle|dead)
                "$goat" --print-c "$name.goat" > generated.c
                grep -q 'g_status = g_f2_i_(g_context,' generated.c
                if grep -Eq 'g_f[123]_r_' generated.c; then exit 1; fi
                if [[ "$name" == dead ]]; then
                    bound=2
                    if grep -q 'g_f1_i_' generated.c; then exit 1; fi
                else
                    bound=3
                    grep -q 'g_status = g_f1_i_(g_context,' generated.c
                    if [[ "$name" == cycle ]]; then
                        grep -q 'g_status = g_f3_i_(g_context,' generated.c
                    fi
                fi ;;
            closed) succeeded=0; test "$(cat reference.err)" = A ;;
            rebound|shadow) mode=auto; attempts=0; succeeded=0 ;;
        esac
        "$goat" --compile --native "$mode" "$name.goat"
        for input in "$name.goat" "$name.gbin"; do
            args=()
            if [[ "$input" == *.gbin ]]; then args=(--run); fi
            "$goat" "${args[@]}" --native "$mode" --save-native report "$input" >actual.out 2>actual.err
            cmp reference.out actual.out
            cmp reference.err actual.err
            tr -d '\r' <report >report.txt
            if [[ -n "$bound" ]]; then grep -qx "bound=$bound" report.txt; fi
            grep -qx "attempts=$attempts" report.txt
            grep -qx "succeeded=$succeeded" report.txt
            grep -qx 'retries=0' report.txt
        done
    done
)
