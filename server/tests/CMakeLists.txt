cmake_minimum_required(VERSION 3.16)
project(playerbot_contracts LANGUAGES CXX)

include(CTest)

set(SERVER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src")

find_package(Threads REQUIRED)
find_path(LUAJIT_INCLUDE_DIR lua.hpp PATHS /usr/include/luajit-2.1 /usr/local/include/luajit-2.1)

set(CONTRACT_STRICT_FLAGS -Wall -Wextra -Werror -ffunction-sections -fdata-sections)

# Shared pure/runtime playerbot translation units compiled once and linked as a
# static archive so each test pulls only the object members it references.
set(PLAYERBOT_STRICT_UNITS
	"${SERVER_SRC_DIR}/playerbot/economy/depot_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/depot_workflow.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/loot_policy.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/loot_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/loot_workflow.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/service_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/hunt/planning_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/hunt/policy.cpp"
	"${SERVER_SRC_DIR}/playerbot/hunt/route_selection.cpp"
	"${SERVER_SRC_DIR}/playerbot/hunt/runtime.cpp"
	"${SERVER_SRC_DIR}/playerbot/nav/navigation.cpp"
	"${SERVER_SRC_DIR}/playerbot/nav/navigation_runtime.cpp"
	"${SERVER_SRC_DIR}/playerbot/nav/navigation_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/equipment_policy.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/goal_planner.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/npc_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/progression_planners.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/progression_runtime.cpp"
	"${SERVER_SRC_DIR}/playerbot/progression/progression_session.cpp"
)

# Units that transitively include legacy TFS headers (e.g., tasks.h, player.h).
set(PLAYERBOT_TFS_HEADER_UNITS
	"${SERVER_SRC_DIR}/playerbot/combat/spell_calibration.cpp"
	"${SERVER_SRC_DIR}/playerbot/combat/spell_runtime.cpp"
	"${SERVER_SRC_DIR}/playerbot/combat/survival_runtime.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/economy.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/recovery_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/service_workflow.cpp"
)

add_library(playerbot_contract_units STATIC
	${PLAYERBOT_STRICT_UNITS}
	${PLAYERBOT_TFS_HEADER_UNITS}
)
target_compile_features(playerbot_contract_units PUBLIC cxx_std_17)
target_include_directories(playerbot_contract_units PUBLIC "${SERVER_SRC_DIR}")
if(LUAJIT_INCLUDE_DIR)
	target_include_directories(playerbot_contract_units PUBLIC "${LUAJIT_INCLUDE_DIR}")
endif()
target_compile_options(playerbot_contract_units PRIVATE ${CONTRACT_STRICT_FLAGS})
set_source_files_properties(${PLAYERBOT_TFS_HEADER_UNITS} PROPERTIES
	COMPILE_OPTIONS "-Wno-reorder;-Wno-missing-field-initializers;-Wno-unused-variable"
)
# navigation_runtime.cpp and depot_* include otpch.h / tasks.h transitively.
set_source_files_properties(
	"${SERVER_SRC_DIR}/playerbot/economy/depot_session.cpp"
	"${SERVER_SRC_DIR}/playerbot/economy/depot_workflow.cpp"
	"${SERVER_SRC_DIR}/playerbot/nav/navigation.cpp"
	"${SERVER_SRC_DIR}/playerbot/nav/navigation_runtime.cpp"
	PROPERTIES COMPILE_OPTIONS "-Wno-reorder;-Wno-missing-field-initializers"
)

set(REGISTERED_TEST_SOURCES "")

function(add_contract_test name)
	cmake_parse_arguments(ARG "OPTIMIZE;LINK_UNITS;TFS_WARNINGS" "" "EXTRA_ARGS" ${ARGN})
	set(src "${CMAKE_CURRENT_SOURCE_DIR}/${name}.cpp")
	list(APPEND REGISTERED_TEST_SOURCES "${name}.cpp")
	set(REGISTERED_TEST_SOURCES "${REGISTERED_TEST_SOURCES}" PARENT_SCOPE)

	add_executable(${name} "${src}")
	target_compile_features(${name} PRIVATE cxx_std_17)
	target_include_directories(${name} PRIVATE "${SERVER_SRC_DIR}")
	if(LUAJIT_INCLUDE_DIR)
		target_include_directories(${name} PRIVATE "${LUAJIT_INCLUDE_DIR}")
	endif()
	target_compile_options(${name} PRIVATE ${CONTRACT_STRICT_FLAGS})
	if(ARG_OPTIMIZE)
		target_compile_options(${name} PRIVATE -O2)
	endif()
	if(ARG_TFS_WARNINGS)
		target_compile_options(${name} PRIVATE -Wno-reorder -Wno-missing-field-initializers)
	endif()
	if(ARG_LINK_UNITS)
		target_link_libraries(${name} PRIVATE playerbot_contract_units)
		target_link_options(${name} PRIVATE -Wl,--gc-sections)
	endif()

	add_test(NAME ${name} COMMAND ${name} ${ARG_EXTRA_ARGS})
endfunction()

# Pure header-only contract tests
add_contract_test(playerbot_encounter_contracts)
add_contract_test(playerbotadversitywait_contracts)
add_contract_test(playerbotapproach_contracts)
add_contract_test(playerbotdamage_contracts)
add_contract_test(playerbotdangersamplekey_contracts)
add_contract_test(playerbotdepottelemetry_contracts)
add_contract_test(playerbotguidedtree_contracts OPTIMIZE)
add_contract_test(playerbothealing_contracts)
add_contract_test(playerbothunttiming_contracts)
add_contract_test(playerbotlifecycle_contracts)
add_contract_test(playerbotlocalblocker_contracts)
add_contract_test(playerbotphysicaldamage_test)
add_contract_test(playerbotplanningbudget_contracts)
add_contract_test(playerbotraidhazards_contracts EXTRA_ARGS "${SERVER_SRC_DIR}/raids.cpp")
add_contract_test(playerbotroutecache_contracts)
add_contract_test(playerbotroutecorridor_contracts)
add_contract_test(playerbotrouting_contracts)
add_contract_test(playerbotsealedgoal_contracts)
add_contract_test(playerbotselllootapproach_contracts)
add_contract_test(playerbotselllootbasket_contracts)
add_contract_test(playerbotselllootfilter_contracts)
add_contract_test(playerbotshortcutheuristic_contracts OPTIMIZE)
add_contract_test(playerbottravelchurn_contracts OPTIMIZE)
add_contract_test(playerbottraffic_contracts)
add_contract_test(playerbottravelsafety_contracts OPTIMIZE)

set(TOPOLOGY_CACHE_TMP "${CMAKE_CURRENT_BINARY_DIR}/topologycache_tmp")
file(MAKE_DIRECTORY "${TOPOLOGY_CACHE_TMP}")
add_contract_test(playerbottopologycache_contracts EXTRA_ARGS "${TOPOLOGY_CACHE_TMP}")

# Contract tests linking shared playerbot units
add_contract_test(playerbot_contracts LINK_UNITS)
add_contract_test(playerbot_equipment_purchase_contracts LINK_UNITS)
add_contract_test(playerbot_loot_contracts LINK_UNITS)
add_contract_test(playerbotdepotworkflow_test LINK_UNITS)
add_contract_test(playerbothuntlearning_test LINK_UNITS)
add_contract_test(playerbotrangedposition_contracts LINK_UNITS)
add_contract_test(playerbotserviceroute_contracts LINK_UNITS TFS_WARNINGS)
add_contract_test(playerbotservicerouteretry_contracts LINK_UNITS TFS_WARNINGS)
add_contract_test(playerbotserviceworkflow_test LINK_UNITS TFS_WARNINGS)
add_contract_test(playerbotsurvival_contracts LINK_UNITS TFS_WARNINGS)
add_contract_test(playerbottrainer_contracts LINK_UNITS TFS_WARNINGS)
add_contract_test(playerbottransientnavigation_contracts LINK_UNITS TFS_WARNINGS)

# Dispatcher/scheduler GameClock contract test using a minimal stub otpch.h.
set(GAMECLOCK_STUB_DIR "${CMAKE_CURRENT_BINARY_DIR}/gameclock_stub")
file(MAKE_DIRECTORY "${GAMECLOCK_STUB_DIR}")
file(WRITE "${GAMECLOCK_STUB_DIR}/otpch.h"
"#define FS_OTPCH_H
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
")
list(APPEND REGISTERED_TEST_SOURCES "gameclock_contracts.cpp")
add_executable(gameclock_contracts
	"${CMAKE_CURRENT_SOURCE_DIR}/gameclock_contracts.cpp"
	"${SERVER_SRC_DIR}/tasks.cpp"
	"${SERVER_SRC_DIR}/scheduler.cpp"
)
target_compile_features(gameclock_contracts PRIVATE cxx_std_17)
target_include_directories(gameclock_contracts PRIVATE "${SERVER_SRC_DIR}")
target_compile_options(gameclock_contracts PRIVATE
	-Wall -Wextra -Werror -Wno-reorder -include "${GAMECLOCK_STUB_DIR}/otpch.h"
)
target_link_libraries(gameclock_contracts PRIVATE Threads::Threads)
add_test(NAME gameclock_contracts COMMAND gameclock_contracts)

# Guard against orphaned C++ contract test files.
file(GLOB ALL_TEST_SOURCES RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
foreach(src ${ALL_TEST_SOURCES})
	list(FIND REGISTERED_TEST_SOURCES "${src}" idx)
	if(idx EQUAL -1)
		message(FATAL_ERROR "Unregistered C++ contract test in server/tests/: ${src}. Register it in server/tests/CMakeLists.txt.")
	endif()
endforeach()
