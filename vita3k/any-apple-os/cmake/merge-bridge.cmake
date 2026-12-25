# Builds libVionBridge.a from the bridge and its static dependencies. Run by the VionBridge target:
#
#   cmake -DLIBS_FILE=... -DOUTPUT=... -DSDK=iphoneos [-DEXPORTS=... -DPLATFORM=ios -DMIN_OS=17.0
#         -DSDK_VERSION=26.2] -P merge-bridge.cmake
#
# LIBS_FILE lists the archives one per line, the bridge's own (libVita3K.a) first. With the Xcode generator
# their paths can still hold Xcode build variables such as ${EFFECTIVE_PLATFORM_NAME}, which Xcode does not
# expand in a custom target's command; they are filled in here from the build environment.
#
# With EXPORTS, the archives are prelinked with `ld -r` into one object that exports only the symbols in
# that file, and the archive holds that object. Without it, the archives are merged as they are.

cmake_minimum_required(VERSION 3.22)

foreach(var LIBS_FILE OUTPUT SDK)
	if(NOT DEFINED ${var})
		message(FATAL_ERROR "merge-bridge.cmake: ${var} is not set")
	endif()
endforeach()

# Xcode build variables, from the environment Xcode runs the target in, else what CMake configured for.
set(effective_platform "-${SDK}")
if(DEFINED ENV{EFFECTIVE_PLATFORM_NAME} AND NOT "$ENV{EFFECTIVE_PLATFORM_NAME}" STREQUAL "")
	set(effective_platform "$ENV{EFFECTIVE_PLATFORM_NAME}")
endif()

function(expand_xcode_variables path out)
	set(result "${path}")
	string(REPLACE "\${EFFECTIVE_PLATFORM_NAME}" "${effective_platform}" result "${result}")
	string(REPLACE "$(EFFECTIVE_PLATFORM_NAME)" "${effective_platform}" result "${result}")
	if(DEFINED ENV{CONFIGURATION} AND NOT "$ENV{CONFIGURATION}" STREQUAL "")
		string(REPLACE "\${CONFIGURATION}" "$ENV{CONFIGURATION}" result "${result}")
		string(REPLACE "$(CONFIGURATION)" "$ENV{CONFIGURATION}" result "${result}")
	endif()
	if(result MATCHES "\\$[({]")
		message(FATAL_ERROR "merge-bridge.cmake: unexpanded build variable in ${result}")
	endif()
	set(${out} "${result}" PARENT_SCOPE)
endfunction()

file(STRINGS "${LIBS_FILE}" listed)
set(libs "")
set(missing "")
foreach(entry IN LISTS listed)
	if(entry STREQUAL "")
		continue()
	endif()
	expand_xcode_variables("${entry}" lib)
	if(NOT EXISTS "${lib}")
		list(APPEND missing "${lib}")
	endif()
	list(APPEND libs "${lib}")
endforeach()
if(missing)
	list(JOIN missing "\n  " missing_text)
	message(FATAL_ERROR "merge-bridge.cmake: these libraries were not built:\n  ${missing_text}")
endif()
if(NOT libs)
	message(FATAL_ERROR "merge-bridge.cmake: ${LIBS_FILE} lists no libraries")
endif()

get_filename_component(output_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")
file(REMOVE "${OUTPUT}")

if(DEFINED EXPORTS AND NOT EXPORTS STREQUAL "")
	foreach(var PLATFORM MIN_OS SDK_VERSION)
		if(NOT DEFINED ${var} OR ${var} STREQUAL "")
			message(FATAL_ERROR "merge-bridge.cmake: ${var} is needed to prelink")
		endif()
	endforeach()

	# The bridge's own archive is loaded whole; the others only for what it uses. -ObjC keeps the
	# Objective-C classes and categories that are only reached at run time (SDL's).
	list(POP_FRONT libs bridge)
	set(prelinked "${output_dir}/VionBridge.o")
	file(REMOVE "${prelinked}")

	execute_process(
		COMMAND xcrun -sdk ${SDK} ld -r -arch arm64 -ObjC
			-platform_version ${PLATFORM} ${MIN_OS} ${SDK_VERSION}
			-exported_symbols_list "${EXPORTS}"
			-o "${prelinked}" -force_load "${bridge}" ${libs}
		RESULT_VARIABLE result)
	if(NOT result EQUAL 0)
		message(FATAL_ERROR "merge-bridge.cmake: prelinking the bridge failed")
	endif()

	execute_process(
		COMMAND xcrun -sdk ${SDK} libtool -static -no_warning_for_no_symbols -o "${OUTPUT}" "${prelinked}"
		RESULT_VARIABLE result)
else()
	execute_process(
		COMMAND xcrun -sdk ${SDK} libtool -static -no_warning_for_no_symbols -o "${OUTPUT}" ${libs}
		RESULT_VARIABLE result)
endif()
if(NOT result EQUAL 0)
	message(FATAL_ERROR "merge-bridge.cmake: writing ${OUTPUT} failed")
endif()
