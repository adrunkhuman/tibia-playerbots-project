#!/bin/sh
# Real search kernel, depot workflow and navigation failure bounds; no live world.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CXX:-c++}" ${CPPFLAGS:-} ${CXXFLAGS:-} -std=c++17 -Wall -Wextra -Werror \
    -Wno-error=reorder -Wno-missing-field-initializers -ffunction-sections -fdata-sections -I"$root/src" \
    "$root/tests/playerbottransientnavigation_contracts.cpp" "$root/src/playerbot/economy/depot_workflow.cpp" \
    "$root/src/playerbot/economy/depot_session.cpp" \
    "$root/src/playerbot/nav/navigation_runtime.cpp" "$root/src/playerbot/nav/navigation_session.cpp" "$root/src/playerbot/nav/navigation.cpp" \
    ${LDFLAGS:-} -Wl,--gc-sections -o "$build/transient-navigation"
"$build/transient-navigation"
