#!/bin/sh
# Pure C++ service workflow regression checks; no server process or database.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CXX:-c++}" ${CPPFLAGS:-} ${CXXFLAGS:-} -std=c++17 -Wall -Wextra -Werror \
    -Wno-error=reorder -Wno-missing-field-initializers -I"$root/src" \
    "$root/tests/playerbotserviceworkflow_test.cpp" \
    "$root/src/playerbot/economy/service_workflow.cpp" \
    "$root/src/playerbot/progression/npc_session.cpp" \
    "$root/src/playerbot/economy/service_session.cpp" \
    "$root/src/playerbot/economy/economy.cpp" \
    ${LDFLAGS:-} -o "$build/playerbotserviceworkflow_test"
"$build/playerbotserviceworkflow_test"
