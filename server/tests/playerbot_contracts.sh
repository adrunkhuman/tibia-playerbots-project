#!/bin/sh
# Pure C++ checks; no server process, database, Docker, or generated repository files.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -I"$root/src" \
    "$root/tests/playerbot_contracts.cpp" "$root/src/playerbot/progression/goal_planner.cpp" \
    "$root/src/playerbot/hunt/runtime.cpp" "$root/src/playerbot/hunt/route_selection.cpp" "$root/src/playerbot/hunt/planning_session.cpp" \
    "$root/src/playerbot/hunt/policy.cpp" "$root/src/playerbot/progression/equipment_policy.cpp" \
    "$root/src/playerbot/progression/progression_planners.cpp" "$root/src/playerbot/nav/navigation_session.cpp" -Wl,--gc-sections -o "$build/playerbot_contracts"
"$build/playerbot_contracts"
