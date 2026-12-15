#!/bin/sh
# Paid trainer-route policy and real progression runtime; no server or database.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CXX:-c++}" ${CPPFLAGS:-} ${CXXFLAGS:-} -std=c++17 -Wall -Wextra -Werror \
    -Wno-error=reorder -ffunction-sections -fdata-sections -I"$root/src" \
    "$root/tests/playerbottrainer_contracts.cpp" "$root/src/playerbot/progression/progression_planners.cpp" \
    "$root/src/playerbot/progression/progression_runtime.cpp" "$root/src/playerbot/progression/progression_session.cpp" \
    "$root/src/playerbot/progression/npc_session.cpp" "$root/src/playerbot/economy/service_session.cpp" \
    "$root/src/playerbot/nav/navigation_runtime.cpp" "$root/src/playerbot/nav/navigation_session.cpp" "$root/src/playerbot/nav/navigation.cpp" \
    ${LDFLAGS:-} -Wl,--gc-sections -o "$build/trainer"
"$build/trainer"
