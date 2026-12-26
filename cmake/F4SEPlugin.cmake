# F4SE plugin target. Included from the root CMakeLists when RFF_BUILD_F4SE=ON.
#
# Library: alandtse/CommonLibF4 (MIT), pinned as the git submodule
# extern/CommonLibF4. One DLL supports both Fallout 4 runtimes:
#   * 1.10.163 "OG" (what downgraders restore), via F4SEPlugin_Query
#   * 1.10.984+ "Next-Gen", via F4SEPlugin_Version
# Addresses come from the Address Library for F4SE Plugins at runtime.
#
# Dependencies (spdlog, rsm-mmio, ...) come from vcpkg; use the "f4se" preset.

set(RFF_COMMONLIBF4_DIR "${CMAKE_SOURCE_DIR}/extern/CommonLibF4" CACHE PATH "CommonLibF4 checkout (alandtse fork)")

if(NOT EXISTS "${RFF_COMMONLIBF4_DIR}/CommonLibF4/CMakeLists.txt")
	message(FATAL_ERROR "CommonLibF4 not found at ${RFF_COMMONLIBF4_DIR}. Run: git submodule update --init --recursive")
endif()

# Runtimes compiled into the DLL. VR is off: it has its own Address Library and is untested.
set(ENABLE_FALLOUT_F4 ON CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_NG ON CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${RFF_COMMONLIBF4_DIR}/CommonLibF4" CommonLibF4 EXCLUDE_FROM_ALL)

add_library(RuntimeFramework SHARED
	src/f4se/Plugin.cpp
	src/f4se/Platform.cpp
	src/f4se/EventSinks.cpp
	src/f4se/Pollers.cpp
	src/f4se/GameActions.cpp
	src/f4se/Papyrus.cpp
	src/f4se/Indicator.cpp
	src/f4se/Stabilization.cpp
	src/f4se/AnimationHook.cpp
	src/f4se/Coalescing.cpp
	src/f4se/VMInspector.cpp
	src/f4se/Version.rc
)
target_compile_features(RuntimeFramework PRIVATE cxx_std_23)
target_link_libraries(RuntimeFramework PRIVATE rff_core CommonLibF4::CommonLibF4)
target_include_directories(RuntimeFramework PRIVATE src/f4se)
target_precompile_headers(RuntimeFramework PRIVATE src/f4se/PCH.h)
target_compile_options(RuntimeFramework PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8 /EHsc /Zi)
# Always emit a PDB (also in Release): crash loggers such as Buffout 4 use it to
# name the functions in crash reports.
target_link_options(RuntimeFramework PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
target_compile_definitions(RuntimeFramework PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _UNICODE)
set_target_properties(RuntimeFramework rff_core PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

# Stage a ready-to-zip mod folder: <build>/dist/Data/...
set(RFF_DIST "${CMAKE_BINARY_DIR}/dist/Data")
add_custom_command(TARGET RuntimeFramework POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E make_directory "${RFF_DIST}/F4SE/Plugins/RuntimeFramework/Rules"
	COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:RuntimeFramework>" "${RFF_DIST}/F4SE/Plugins/"
	COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_PDB_FILE:RuntimeFramework>" "${RFF_DIST}/F4SE/Plugins/"
	COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_SOURCE_DIR}/config/RuntimeFramework.ini" "${RFF_DIST}/F4SE/Plugins/"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/rules" "${RFF_DIST}/F4SE/Plugins/RuntimeFramework/Rules/examples"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/papyrus/Source" "${RFF_DIST}/Scripts/Source"
	VERBATIM)
