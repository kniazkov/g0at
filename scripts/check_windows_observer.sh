#!/usr/bin/env bash
# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.
set -euo pipefail
source scripts/windows_shell_pid.sh
root_pid=$(windows_shell_pid)
output=build/ci/observer-control
mode=${1:-normal}
case "$mode" in
    normal) delay=0 ;;
    delayed) delay=20; output="$output/delayed" ;;
    *) printf 'Unknown Windows observer control mode: %s\n' "$mode" >&2; exit 2 ;;
esac
mkdir -p "$output"
: > "$output/phases.txt"
rm -f "$output/stop" "$output/child.pid" "$output/child.pid.tmp" \
    "$output/processes.jsonl" "$output/observer-finished.txt" "$output/observer-finished-snapshot.txt" \
    "$output/observer-errors.txt"
export GOAT_OBSERVER_CONTROL_DIR GOAT_OBSERVER_DELAY_SECONDS=$delay
GOAT_OBSERVER_CONTROL_DIR=$(cygpath -w "$PWD/$output")
# GNU timeout provides a bounded wait independent of shell loop scheduling. The
# foreground mode does not signal the invoking MSYS2 shell or its other jobs.
command -v timeout >/dev/null || { echo 'Missing MSYS2 coreutils timeout' >&2; exit 1; }
timeout --version
phase=initializing
phase_log() {
    printf '%s phase=%s root=%s mode=%s %s\n' "$(date -u +%FT%TZ)" "$phase" "$root_pid" "$mode" "$*" |
        tee -a "$output/phases.txt"
}
phase=launch
phase_log "starting native child, deliberate readiness delay=${delay}s"
# A native child launched via the same MSYS2 background path as production.
# Publish only a complete PID, after the actual PowerShell child has started.
powershell.exe -NoProfile -Command '
    $ErrorActionPreference = "Stop"
    $dir = $env:GOAT_OBSERVER_CONTROL_DIR
    $stop = Join-Path $dir "stop"
    $delay = [int]$env:GOAT_OBSERVER_DELAY_SECONDS
    if ($delay -gt 0) { Start-Sleep -Seconds $delay }
    if (Test-Path $stop) { throw "Child cancelled before readiness" }
    $temp = Join-Path $dir "child.pid.tmp"
    $PID | Set-Content -LiteralPath $temp -Encoding Ascii
    [IO.File]::Move($temp, (Join-Path $dir "child.pid"))
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while (!(Test-Path $stop)) {
        if ($clock.Elapsed.TotalSeconds -ge 120) { throw "Child watchdog: stop marker was not received" }
        Start-Sleep -Milliseconds 100
    }
' > "$output/child-console.txt" 2>&1 &
child=$!
# Poll only our tracked MSYS2 background job. Never wait indefinitely for a
# failed control, or signal a PID which no longer belongs to this shell job.
wait_child_gone() {
    timeout --foreground --kill-after=2s "$1" bash -c '
        while kill -0 "$1" 2>/dev/null; do sleep 0.1; done
    ' _ "$child"
}
terminate_child() {
    if jobs -pr | grep -Fxq "$child"; then
        kill "$1" "$child" 2>/dev/null || true
    fi
}
cleanup() {
    local result=$? child_status=0 cleanup_failed=0
    trap - EXIT
    set +e
    phase_log "leaving primary phase with status=$result, shell child=$child"
    phase=cleanup
    touch "$output/stop" || cleanup_failed=1
    if ! wait_child_gone 20s; then
        cleanup_failed=1
        phase_log 'child did not stop within 20s; terminating own background job'
        terminate_child -TERM
        if ! wait_child_gone 5s; then
            terminate_child -KILL
            wait_child_gone 5s || phase_log 'child remained alive after bounded termination'
        fi
    fi
    if kill -0 "$child" 2>/dev/null; then
        cleanup_failed=1
        phase_log 'cannot reap child safely; refusing an unbounded wait'
    else
        wait "$child"
        child_status=$?
        phase_log "child exit status=$child_status"
        ((child_status == 0)) || cleanup_failed=1
    fi
    if ((result != 0 || cleanup_failed != 0)); then
        printf 'Windows observer control failed: primary=%s cleanup=%s (see %s/phases.txt and child-console.txt)\n' \
            "$result" "$cleanup_failed" "$output" >&2
        ((result != 0)) || result=1
    fi
    exit "$result"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
phase=readiness
phase_log "waiting up to 60s for native child PID; shell child=$child"
# Atomic publication means an existing marker is complete, never a partial PID.
# An expired/failed handshake must be reported before cleanup can create stop.
if child_pid=$(timeout --foreground --kill-after=2s 60s bash -c '
    while :; do
        if [[ -f "$1" ]]; then
            mapfile -t lines < "$1" || exit 2
            [[ ${#lines[@]} -eq 1 ]] || exit 2
            pid=${lines[0]}
            pid=${pid%$'"'"'\r'"'"'}
            [[ "$pid" =~ ^[1-9][0-9]*$ && ${#pid} -le 10 ]] || exit 2
            ((10#$pid <= 2147483647)) || exit 2
            printf "%s\n" "$pid"
            exit 0
        fi
        kill -0 "$2" 2>/dev/null || exit 3
        sleep 0.1
    done
' _ "$output/child.pid" "$child"); then
    phase_log "native child ready PID=$child_pid"
else
    status=$?
    phase_log "readiness failed status=$status (124=deadline, 2=invalid PID, 3=child exited)"
    exit "$status"
fi
phase=snapshot
phase_log "observing native child PID=$child_pid"
timeout --foreground --kill-after=5s 45s powershell.exe -NoProfile -ExecutionPolicy Bypass \
    -File scripts/observe_windows_build.ps1 \
    -RootProcessId "$root_pid" -OutputDirectory "$GOAT_OBSERVER_CONTROL_DIR" -IntervalSeconds 1 -MaxSeconds 3 \
    2>&1 | tee "$output/observer-console.txt"
phase=verify-snapshot
phase_log "verifying native child PID=$child_pid and observer completion"
timeout --foreground --kill-after=5s 45s powershell.exe -NoProfile -Command '
    $ErrorActionPreference = "Stop"
    $dir = $env:GOAT_OBSERVER_CONTROL_DIR
    $childId = [int](Get-Content (Join-Path $dir "child.pid"))
    $records = @(Get-Content (Join-Path $dir "processes.jsonl") | ForEach-Object { $_ | ConvertFrom-Json })
    $found = @($records | ForEach-Object { $_.processes } | Where-Object { $_.pid -eq $childId })
    if ($found.Count -eq 0) { throw "Observer missed native child PID $childId" }
    if (!(Test-Path (Join-Path $dir "observer-finished.txt"))) { throw "Observer did not finish" }
' 2>&1 | tee "$output/verify-console.txt"
phase=verify-stop
before=$(wc -l < "$output/processes.jsonl")
phase_log "requesting stop after $before records"
# Preserve the first completion marker; the stopped observer must finish too.
mv "$output/observer-finished.txt" "$output/observer-finished-snapshot.txt"
touch "$output/stop"
timeout --foreground --kill-after=5s 45s powershell.exe -NoProfile -ExecutionPolicy Bypass \
    -File scripts/observe_windows_build.ps1 \
    -RootProcessId "$root_pid" -OutputDirectory "$GOAT_OBSERVER_CONTROL_DIR" -MaxSeconds 3 \
    2>&1 | tee "$output/stop-console.txt"
[[ $(wc -l < "$output/processes.jsonl") == "$before" ]] || {
    phase_log 'observer wrote a snapshot after stop'; exit 1;
}
[[ -s "$output/observer-finished.txt" ]] || {
    phase_log 'stopped observer did not finish'; exit 1;
}
phase=passed
phase_log "observed child PID=$child_pid, stop preserved $before records"
