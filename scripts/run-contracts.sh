#!/bin/sh
# Run all non-Docker C++ and Lua contract suites in parallel.
# Intended for both local development (inside the builder container or a host
# with server development headers) and GitHub Actions.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"

jobs="${CONTRACT_JOBS:-$(nproc 2>/dev/null || echo 4)}"
export CPPFLAGS="${CPPFLAGS:--I/usr/include/luajit-2.1}"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Build list of commands: every C++ contract script + standalone Lua contracts.
{
    for script in server/tests/*.sh; do
        printf 'sh %s\n' "$script"
    done
    for script in server/tests/*_contracts.lua scripts/test-*.lua; do
        [ -f "$script" ] || continue
        printf 'luajit %s\n' "$script"
    done
} > "$tmp/jobs.txt"

total=$(wc -l < "$tmp/jobs.txt")
printf 'Running %s C++/Lua contract suites across %s workers...\n' "$total" "$jobs"

fail_flag="$tmp/failed"
xargs -P "$jobs" -I{} sh -c '
    cmd="$1"
    fail="$2"
    out=$(mktemp)
    if sh -c "$cmd" >"$out" 2>&1; then
        printf "PASS %s\n" "$cmd"
        rm -f "$out"
    else
        printf "FAIL %s\n" "$cmd" >&2
        cat "$out" >&2
        rm -f "$out"
        touch "$fail"
        exit 1
    fi
' _ '{}' "$fail_flag" < "$tmp/jobs.txt" || true

if [ -f "$fail_flag" ]; then
    echo "One or more contract suites failed." >&2
    exit 1
fi
printf 'All %s C++/Lua contract suites passed.\n' "$total"
