#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
cat >"$build/otpch.h" <<'EOF'
#define FS_OTPCH_H
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <forward_list>
#include <functional>
#include <iomanip>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
EOF
"${CXX:-c++}" -std=c++17 -pthread -Wall -Wextra -Werror -Wno-reorder \
    -include "$build/otpch.h" -I"$root/src" \
    "$root/tests/gameclock_contracts.cpp" \
    "$root/src/tasks.cpp" \
    "$root/src/scheduler.cpp" \
    -o "$build/gameclock_contracts"
"$build/gameclock_contracts"
