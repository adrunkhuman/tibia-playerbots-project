#!/bin/sh
# Pure C++ depot workflow regression checks; no server process or database.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CXX:-c++}" ${CPPFLAGS:-} ${CXXFLAGS:-} -std=c++17 -Wall -Wextra -Werror -I"$root/src" \
    "$root/tests/playerbotdepotworkflow_test.cpp" \
    "$root/src/playerbotdepotworkflow.cpp" \
    "$root/src/playerbotdepotsession.cpp" \
    ${LDFLAGS:-} -o "$build/playerbotdepotworkflow_test"
"$build/playerbotdepotworkflow_test"
