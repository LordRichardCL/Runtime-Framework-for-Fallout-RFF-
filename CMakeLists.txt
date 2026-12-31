cmake_minimum_required(VERSION 3.21)

project(RuntimeFramework VERSION 0.21.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RFF_BUILD_TESTS "Build the core unit tests" ON)
option(RFF_BUILD_F4SE "Build the F4SE plugin DLL (Windows + CommonLibF4 required)" OFF)

# ---------------------------------------------------------------------------
# Core: engine-agnostic runtime (event bus, tasks, data, rules, safety net).
# Builds and tests on any platform.
# ---------------------------------------------------------------------------
add_library(rff_core STATIC
	src/core/Types.cpp
	src/core/Log.cpp
	src/core/Config.cpp
	src/core/Event.cpp
	src/core/EventQueue.cpp
	src/core/EventBus.cpp
	src/core/Safety.cpp
	src/core/Serialization.cpp
	src/core/TaskManager.cpp
	src/core/DataStore.cpp
	src/core/Caches.cpp
	src/core/Json.cpp
	src/core/Rules.cpp
	src/core/Runtime.cpp
	src/core/CApi.cpp
	src/core/SelfTest.cpp
	src/core/Status.cpp
	src/core/PapyrusLog.cpp
	src/core/PapyrusMonitor.cpp
	src/core/StormDetector.cpp
	src/core/Analysis.cpp
	src/core/AnimationGate.cpp
	src/core/BacklogCensus.cpp
	src/core/BacklogRelief.cpp
	src/core/RunawayThrottle.cpp
	src/core/ScriptProfile.cpp
	src/core/CoalescingGate.cpp
)
target_include_directories(rff_core PUBLIC include)
set_target_properties(rff_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

find_package(Threads REQUIRED)
target_link_libraries(rff_core PUBLIC Threads::Threads)

if(MSVC)
	target_compile_options(rff_core PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
	target_compile_definitions(rff_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
else()
	target_compile_options(rff_core PRIVATE -Wall -Wextra -Wpedantic -Wno-multichar)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(RFF_BUILD_TESTS)
	enable_testing()
	add_executable(rff_tests
		tests/TestMain.cpp
		tests/TestTypes.cpp
		tests/TestEventBus.cpp
		tests/TestTasks.cpp
		tests/TestData.cpp
		tests/TestRules.cpp
		tests/TestRuntime.cpp
		tests/TestMonitor.cpp
		tests/TestCoalescing.cpp
		tests/TestRelief.cpp
		tests/TestAnimationGate.cpp
		tests/TestCensus.cpp
		tests/TestThrottle.cpp
		tests/TestScriptProfile.cpp
		tests/TestAnalysis.cpp
	)
	target_link_libraries(rff_tests PRIVATE rff_core)
	target_include_directories(rff_tests PRIVATE tests)
	target_compile_definitions(rff_tests PRIVATE RFF_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
	add_test(NAME rff_tests COMMAND rff_tests)

	add_executable(rff_bench bench/Bench.cpp)
	target_link_libraries(rff_bench PRIVATE rff_core)

	# Offline replay of a Papyrus.0.log through the stabilization detectors.
	add_executable(rff_replay tools/replay/Replay.cpp)
	target_link_libraries(rff_replay PRIVATE rff_core)
	add_test(NAME rff_replay_sample
		COMMAND rff_replay ${CMAKE_SOURCE_DIR}/tests/data/papyrus_sample.log --throttle Alternate --json ${CMAKE_BINARY_DIR}/replay_sample.json)
	set_tests_properties(rff_replay_sample PROPERTIES PASS_REGULAR_EXPRESSION "runaway script followersscript")
endif()

# ---------------------------------------------------------------------------
# F4SE plugin (Windows only). Point RFF_COMMONLIBF4_DIR at a CommonLibF4
# checkout, or make the CommonLibF4 package findable (vcpkg / CMAKE_PREFIX_PATH).
# ---------------------------------------------------------------------------
if(RFF_BUILD_F4SE)
	if(NOT WIN32)
		message(FATAL_ERROR "RFF_BUILD_F4SE requires a Windows (MSVC) toolchain")
	endif()
	include(cmake/F4SEPlugin.cmake)
endif()
