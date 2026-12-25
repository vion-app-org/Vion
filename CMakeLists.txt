cmake_minimum_required(VERSION 3.22)

if(CMAKE_SYSTEM_NAME STREQUAL "Android")
	set(ANDROID 1)
	set(VCPKG_TARGET_ANDROID 1)
	# this file must be included before everything else
	include("cmake/vcpkg_android.cmake")
endif()

project(Vita3K)

# Detects the amount of processors of the host machine and forwards the result to CPU_COUNT
include(ProcessorCount)
ProcessorCount(CPU_COUNT)

# VITA3K_NO_JIT builds without the Dynarmic JIT, which iOS and iPadOS need. The option is declared
# here since the externals and the cpu library both read it.
option(VITA3K_NO_JIT "Build only the interpreter CPU backend, without the Dynarmic JIT" ON)

# Define the Architecture variable, right now it should only contain "x86_64" or "arm64"
include("external/dynarmic/CMakeModules/DetectArchitecture.cmake")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if (IOS)
	set(CMAKE_OSX_DEPLOYMENT_TARGET 17.0)
else()
	set(CMAKE_OSX_DEPLOYMENT_TARGET 13.3)
endif()

# workaround for SDL due to cmake bug
# https://github.com/libsdl-org/SDL/issues/6454
# https://gitlab.kitware.com/cmake/cmake/-/issues/24104
if(APPLE)
    enable_language(OBJC)
endif()

if(ANDROID)
	set(CMAKE_SYSROOT "")
	set(CMAKE_OSX_SYSROOT "")
	set_property(GLOBAL
	PROPERTY
	NO_SYSTEM_FROM_IMPORTED ON
	)

	string(APPEND CMAKE_CXX_FLAGS " -Wl,-Bsymbolic -Wno-unused-command-line-argument")
	string(APPEND CMAKE_C_FLAGS " -Wl,-Bsymbolic -Wno-unused-command-line-argument")

	if(CMAKE_BUILD_TYPE STREQUAL "Release")
		set(CMAKE_C_VISIBILITY_PRESET hidden)
		set(CMAKE_CXX_VISIBILITY_PRESET hidden)
		set(CMAKE_VISIBILITY_INLINES_HIDDEN 1)
	endif()
endif()

if(((WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND ARCHITECTURE STREQUAL "x86_64") OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
	option(USE_DISCORD_RICH_PRESENCE "Build Vita3K with Discord Rich Presence" ON)
endif()

option(FORCE_BUILD_OPENSSL_MAC OFF)

if("${CMAKE_CXX_COMPILER_LAUNCHER}" STREQUAL "")
	find_program(CCACHE_PROGRAM ccache)
	if(CCACHE_PROGRAM)
		set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
		set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
	endif()
endif()

if(MSVC)
	string(REPLACE "/Zi" "/Z7" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
	string(REPLACE "/Zi" "/Z7" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
	string(REPLACE "/Zi" "/Z7" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
	string(REPLACE "/Zi" "/Z7" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
	string(REPLACE "/Zi" "/Z7" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
	string(REPLACE "/Zi" "/Z7" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

enable_testing()

cmake_policy(SET CMP0069 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0069 NEW)

set(lto_usage_mode ALWAYS RELEASE_ONLY NEVER)
set(USE_LTO RELEASE_ONLY CACHE STRING "Use interprocedural optimization/link time optimization")
set_property(CACHE USE_LTO PROPERTY STRINGS ${lto_usage_mode})

if (NOT (USE_LTO STREQUAL "NEVER"))
	include(CheckIPOSupported)
	if(ANDROID)
		# https://gitlab.kitware.com/cmake/cmake/-/issues/21772
		STRING(REPLACE "-fuse-ld=gold" "" CMAKE_CXX_LINK_OPTIONS_IPO "${CMAKE_CXX_LINK_OPTIONS_IPO}")
		STRING(REPLACE "-fuse-ld=gold" "" CMAKE_C_LINK_OPTIONS_IPO "${CMAKE_C_LINK_OPTIONS_IPO}")
		set(ipo_supported TRUE)
	else()
		check_ipo_supported(RESULT ipo_supported OUTPUT ipo_supported_error)
	endif()

	if( ipo_supported )
		if (USE_LTO STREQUAL "ALWAYS")
			set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
		elseif (USE_LTO STREQUAL "RELEASE_ONLY")
			set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
		endif()
	else()
		message(STATUS "IPO / LTO not supported: <${ipo_supported_error}>")
		set(USE_LTO NEVER CACHE STRING "Use interprocedural optimization/link time optimization")
	endif()
endif()


############################
########## Boost ###########
############################

option(VITA3K_FORCE_CUSTOM_BOOST "Force Vita3K build process to use the Boost version included with the repository" OFF)
option(VITA3K_FORCE_SYSTEM_BOOST "Force Vita3K build process to use the Boost version in the system and CMake's default paths and ignore the Boost version included with Vita3K" OFF)

# Only header-only Boost libraries are used, so no Boost compilation is needed
macro(get_boost)
	set(Boost_NO_WARN_NEW_VERSIONS 1)

	if(IOS)
		set(DEVICE_TYPE "iphoneos")
		if(${CMAKE_OSX_SYSROOT} STREQUAL "iphonesimulator" OR ${CMAKE_OSX_SYSROOT} MATCHES "iPhoneSimulator")
			set(DEVICE_TYPE "iphonesimulator")
		endif()

		set(Boost_ROOT "$ENV{HOME}/.local/${DEVICE_TYPE}")
		set(Boost_INCLUDE_DIR "$ENV{HOME}/.local/${DEVICE_TYPE}/include")
		set(Boost_LIBRARY_DIR "$ENV{HOME}/.local/${DEVICE_TYPE}/lib")
	endif()
	
	if(VITA3K_FORCE_SYSTEM_BOOST)
		find_package(Boost 1.82 REQUIRED)
	elseif(NOT VITA3K_FORCE_CUSTOM_BOOST)
		find_package(Boost 1.82 QUIET)
	endif()

	if(NOT Boost_FOUND)
		message(STATUS "Using the Boost headers included with the repository")
		set(BOOST_ROOT "${CMAKE_SOURCE_DIR}/external/boost")
		set(BOOST_INCLUDEDIR "${CMAKE_SOURCE_DIR}/external/boost")
		set(Boost_NO_BOOST_CMAKE ON)
		set(Boost_NO_SYSTEM_PATHS ON)
		find_package(Boost 1.82 REQUIRED)
	endif()
endmacro(get_boost)

get_boost()

# The slice of an iOS xcframework that matches the SDK being built: the device slice (ios-arm64) or the
# simulator slice (ios-arm64-simulator, ios-arm64_x86_64-simulator).
function(vion_xcframework_slice xcframework out)
	if(CMAKE_OSX_SYSROOT STREQUAL "iphonesimulator" OR CMAKE_OSX_SYSROOT MATCHES "iPhoneSimulator")
		file(GLOB slices LIST_DIRECTORIES true "${xcframework}/ios-*-simulator")
	else()
		file(GLOB slices LIST_DIRECTORIES true "${xcframework}/ios-arm64*")
		list(FILTER slices EXCLUDE REGEX "-(simulator|maccatalyst)$")
	endif()
	list(LENGTH slices count)
	if(NOT count EQUAL 1)
		message(FATAL_ERROR "${xcframework}: expected one iOS slice for ${CMAKE_OSX_SYSROOT}, found ${count}")
	endif()
	set(${out} "${slices}" PARENT_SCOPE)
endfunction()

# iOS and iPadOS: use the host app's FFmpeg instead of the prebuilt one Vion downloads. The folder holds
# libavcodec.xcframework, libavformat.xcframework and the rest as dynamic frameworks, such as Folium's
# Dependencies/FFmpeg. An app can embed only one libavcodec.framework, so Vion has to use the one the app ships;
# the app links and embeds them.
set(VION_FFMPEG_DIR "" CACHE PATH "iOS: folder of FFmpeg xcframeworks to use instead of the prebuilt ones (the app links and embeds them)")

# iOS and iPadOS: use the host app's SDL3.xcframework (a dynamic SDL3.framework, such as the one Folium embeds)
# instead of building SDL into the bridge. An app can only hold one SDL: a second copy duplicates SDL's
# Objective-C classes ("Class SDL_UIKitWindowData is implemented in both ...") and runs two SDL instances.
# The bridge then leaves its SDL calls to the app's link, so the app must link and embed that framework.
set(VION_SDL3_XCFRAMEWORK "" CACHE PATH "iOS: SDL3.xcframework to use instead of building SDL (the app links and embeds it)")
set(vita3k_sdl3_find_args "")
if(IOS AND VION_SDL3_XCFRAMEWORK)
	vion_xcframework_slice("${VION_SDL3_XCFRAMEWORK}" sdl3_slice)
	if(NOT EXISTS "${sdl3_slice}/SDL3.framework/CMake/SDL3Config.cmake")
		message(FATAL_ERROR "VION_SDL3_XCFRAMEWORK: ${sdl3_slice}/SDL3.framework has no CMake package files")
	endif()
	message(STATUS "Using SDL3 from ${sdl3_slice}/SDL3.framework")
	set(VITA3K_USE_SYSTEM_SDL ON)
	set(vita3k_sdl3_find_args PATHS "${sdl3_slice}/SDL3.framework/CMake" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
endif()

option(VITA3K_USE_SYSTEM_SDL "Use the SDL3 version in the system instead of building the one included with Vita3K" OFF)

if(VITA3K_USE_SYSTEM_SDL)
	find_package(SDL3 3.4 REQUIRED CONFIG ${vita3k_sdl3_find_args})
endif()

if(APPLE)
	option(VITA3K_USE_SYSTEM_MOLTENVK "Use the MoltenVK version in the system instead of downloading the prebuilt one" OFF)
	if(IOS)
		# Link MoltenVK statically on iOS and iPadOS, so the host app does not embed a MoltenVK framework.
		option(VITA3K_STATIC_MOLTENVK "Use the static MoltenVK xcframework on iOS and iPadOS" ON)
	endif()
endif()

if(WIN32)
	add_compile_definitions("_SILENCE_ALL_CXX17_DEPRECATION_WARNINGS" "_CRT_SECURE_NO_WARNINGS" "NOMINMAX")
endif()

# Disable inclusion of timestamps in precompiled headers on Windows
if(CMAKE_HOST_WIN32 AND (CMAKE_CXX_COMPILER_ID STREQUAL "Clang"))
	string(APPEND CMAKE_C_FLAGS " -Xclang -fno-pch-timestamp")
	string(APPEND CMAKE_CXX_FLAGS " -Xclang -fno-pch-timestamp")
endif()

# Allow per-translation-unit parallel builds when using MSVC
if(CMAKE_GENERATOR MATCHES "Visual Studio" AND (CMAKE_C_COMPILER_ID MATCHES "MSVC|Intel|Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "MSVC|Intel|Clang"))
	string(APPEND CMAKE_C_FLAGS " /MP")
	string(APPEND CMAKE_CXX_FLAGS " /MP")
endif()

add_subdirectory(external)
add_subdirectory(vita3k)
add_subdirectory(tools/gen-modules)
