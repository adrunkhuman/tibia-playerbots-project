#!/bin/sh
# Build and run all non-Docker C++ (CMake/CTest) and standalone Lua contract suites.
# Intended for both local development (inside the toolchain container or a host
# with server development headers) and GitHub Actions.
# Optional arguments are forwarded to ctest (e.g. -R playerbot_contracts); when
# arguments are given, only matching C++ suites are built and run.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"

jobs="${CONTRACT_JOBS:-$(nproc 2>/dev/null || echo 4)}"
export CPPFLAGS="${CPPFLAGS:--I/usr/include/luajit-2.1}"

cleanup_build=0
if [ -n "${CONTRACTS_BUILD_DIR:-}" ]; then
    build_dir="$CONTRACTS_BUILD_DIR"
    mkdir -p "$build_dir"
else
    build_dir=$(mktemp -d)
    cleanup_build=1
fi
tmp=$(mktemp -d)
cleanup() {
    rm -rf "$tmp"
    if [ "$cleanup_build" = "1" ]; then
        rm -rf "$build_dir"
    fi
}
trap cleanup EXIT HUP INT TERM

cmake_args=""
if command -v ninja >/dev/null 2>&1; then
    cmake_args="$cmake_args -G Ninja"
fi
if command -v ccache >/dev/null 2>&1; then
    cmake_args="$cmake_args -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
fi

cxx_flags="${CPPFLAGS:-} ${CXXFLAGS:-}"
# shellcheck disable=SC2086
cmake -S "$root/server/tests" -B "$build_dir" $cmake_args \
    -DCMAKE_CXX_FLAGS="$cxx_flags" >/dev/null
cmake --build "$build_dir" --parallel "$jobs"

if [ "$#" -gt 0 ]; then
    ctest --test-dir "$build_dir" --output-on-failure --parallel "$jobs" "$@"
    exit 0
fi

ctest --test-dir "$build_dir" --output-on-failure --parallel "$jobs"

# Run standalone Lua contract suites in parallel.
{
    for script in server/tests/*_contracts.lua scripts/test-*.lua; do
        [ -f "$script" ] || continue
        printf 'luajit %s\n' "$script"
    done
} > "$tmp/lua_jobs.txt"

lua_total=$(wc -l < "$tmp/lua_jobs.txt")
printf 'Running %s Lua contract suites across %s workers...\n' "$lua_total" "$jobs"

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
' _ '{}' "$fail_flag" < "$tmp/lua_jobs.txt" || true

if [ -f "$fail_flag" ]; then
    echo "One or more Lua contract suites failed." >&2
    exit 1
fi
printf 'All C++ and Lua contract suites passed.\n'
