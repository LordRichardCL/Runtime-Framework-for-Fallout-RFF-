# F4SE plugin target. Included from the root CMakeLists when RFF_BUILD_F4SE=ON.
#
# CommonLibF4 is consumed either as a package (vcpkg/CMAKE_PREFIX_PATH) or from
# a source checkout given by RFF_COMMONLIBF4_DIR. Pin a revision that supports
# the runtime you target (1.10.163 "OG/downgraded" is the primary target).

set(RFF_COMMONLIBF4_DIR "" CACHE PATH "Path to a CommonLibF4 source checkout (optional)")

if(RFF_COMMONLIBF4_DIR)
	add_subdirectory("${RFF_COMMONLIBF4_DIR}" CommonLibF4 EXCLUDE_FROM_ALL)
	set(RFF_COMMONLIB_TARGET CommonLibF4::CommonLibF4)
	if(NOT TARGET CommonLibF4::CommonLibF4 AND TARGET CommonLibF4)
		set(RFF_COMMONLIB_TARGET CommonLibF4)
	endif()
else()
	find_package(CommonLibF4 CONFIG REQUIRED)
	set(RFF_COMMONLIB_TARGET CommonLibF4::CommonLibF4)
endif()

add_library(RuntimeFramework SHARED
	src/f4se/Plugin.cpp
	src/f4se/Platform.cpp
	src/f4se/EventSinks.cpp
	src/f4se/Pollers.cpp
	src/f4se/GameActions.cpp
	src/f4se/Papyrus.cpp
	src/f4se/Version.rc
)
target_link_libraries(RuntimeFramework PRIVATE rff_core ${RFF_COMMONLIB_TARGET})
target_include_directories(RuntimeFramework PRIVATE src/f4se)
target_precompile_headers(RuntimeFramework PRIVATE src/f4se/PCH.h)
target_compile_options(RuntimeFramework PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8 /EHsc)
target_compile_definitions(RuntimeFramework PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _UNICODE)
set_target_properties(RuntimeFramework PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_target_properties(rff_core PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Stage a ready-to-zip mod folder: build/dist/Data/...
set(RFF_DIST "${CMAKE_BINARY_DIR}/dist/Data")
add_custom_command(TARGET RuntimeFramework POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E make_directory "${RFF_DIST}/F4SE/Plugins/RuntimeFramework/Rules"
	COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:RuntimeFramework>" "${RFF_DIST}/F4SE/Plugins/"
	COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_SOURCE_DIR}/config/RuntimeFramework.ini" "${RFF_DIST}/F4SE/Plugins/"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/rules" "${RFF_DIST}/F4SE/Plugins/RuntimeFramework/Rules/examples"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/papyrus/Source" "${RFF_DIST}/Scripts/Source"
	VERBATIM)
