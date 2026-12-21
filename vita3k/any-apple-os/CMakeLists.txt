# any-apple-os: the Vion bridge as a static library for iOS and iPadOS.
#
# This folder adds the bridge sources to the `vita3k` static library and then builds:
#   VionBridge          one merged static library (libVionBridge.a) holding the bridge and every
#                       static Vita3K and third-party library it needs
#   VionBridgePackage   a folder ready to drop into another Xcode project: the merged library,
#                       its public headers and module map, the FFmpeg and MoltenVK xcframeworks,
#                       the bundle resources and an .xcconfig with the linker flags
#
# build-xcframework.sh runs both for the device and simulator SDKs and wraps the results in
# VionBridge.xcframework. See README.md in this folder for how to add it to an app.

if(NOT IOS)
	message(FATAL_ERROR "any-apple-os builds the iOS and iPadOS bridge library; configure with CMAKE_SYSTEM_NAME=iOS")
endif()

# Kept in the cache because vion_bridge_finalize runs later, in the top-level directory scope.
set(VION_BRIDGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL "")
set(VION_BRIDGE_PUBLIC_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/include" CACHE INTERNAL "")

target_sources(vita3k PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/src/ios_bridge.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/include/VionBridge/ios_bridge.h"
)
target_include_directories(vita3k PUBLIC "${VION_BRIDGE_PUBLIC_INCLUDE}")

if(CMAKE_OSX_SYSROOT STREQUAL "iphonesimulator" OR CMAKE_OSX_SYSROOT MATCHES "iPhoneSimulator")
	set(VION_BRIDGE_SDK "iphonesimulator" CACHE INTERNAL "")
else()
	set(VION_BRIDGE_SDK "iphoneos" CACHE INTERNAL "")
endif()

set(VION_BRIDGE_OUTPUT_DIR "${CMAKE_BINARY_DIR}/VionBridge/${VION_BRIDGE_SDK}" CACHE PATH
	"Where the merged library and the package folder are written")

# Frameworks and system libraries the merged library needs from the SDK. The static
# dependencies add their own below when they declare them; this list covers what MoltenVK,
# SDL3, cubeb and FFmpeg need on iOS even when their CMake files do not say so.
set(VION_BRIDGE_SYSTEM_FRAMEWORKS
	AudioToolbox AVFoundation CoreAudio CoreBluetooth CoreFoundation CoreGraphics CoreHaptics
	CoreMedia CoreMotion CoreServices CoreVideo Foundation GameController IOSurface Metal
	MetalKit QuartzCore Security UIKit VideoToolbox
	CACHE INTERNAL ""
)
set(VION_BRIDGE_SYSTEM_LIBRARIES c++ CACHE INTERNAL "")

# Walks the link graph of `root` and returns every static archive it pulls in: CMake static
# library targets as $<TARGET_FILE:...> and imported or prebuilt .a files as paths. Frameworks
# found on the way are returned in `frameworks`. FFmpeg's xcframeworks are dynamic and are
# shipped next to the library instead, so they are skipped here.
function(vion_collect_static_libraries root out_libs out_frameworks)
	set(queue "${root}")
	set(seen "")
	set(libs "")
	set(frameworks "")

	while(queue)
		list(POP_FRONT queue item)

		if(item STREQUAL "" OR item MATCHES "^::@")
			continue()
		endif()
		if(item MATCHES "^\\$<LINK_ONLY:(.+)>$")
			set(item "${CMAKE_MATCH_1}")
		endif()
		if(item MATCHES "^\\$<LINK_LIBRARY:FRAMEWORK,([^>]+)>$")
			string(REPLACE "," ";" names "${CMAKE_MATCH_1}")
			list(APPEND frameworks ${names})
			continue()
		endif()
		if(item MATCHES "^-framework[ ,]+(.+)$")
			list(APPEND frameworks "${CMAKE_MATCH_1}")
			continue()
		endif()
		if(item MATCHES "^-Wl,-(weak_)?framework,(.+)$")
			list(APPEND frameworks "${CMAKE_MATCH_2}")
			continue()
		endif()
		# Other generator expressions (config or platform conditions) are not followed.
		if(item MATCHES "^\\$<" OR item MATCHES "^-")
			continue()
		endif()

		if(item IN_LIST seen)
			continue()
		endif()
		list(APPEND seen "${item}")

		if(TARGET "${item}")
			get_target_property(aliased "${item}" ALIASED_TARGET)
			if(aliased)
				list(APPEND queue "${aliased}")
				continue()
			endif()

			get_target_property(type "${item}" TYPE)
			get_target_property(imported "${item}" IMPORTED)

			if(imported)
				if(type STREQUAL "STATIC_LIBRARY" OR type STREQUAL "UNKNOWN_LIBRARY")
					foreach(prop IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_NOCONFIG IMPORTED_LOCATION)
						get_target_property(location "${item}" ${prop})
						if(location)
							if(location MATCHES "\\.a$")
								list(APPEND libs "${location}")
							endif()
							break()
						endif()
					endforeach()
				endif()
			elseif(type STREQUAL "STATIC_LIBRARY")
				list(APPEND libs "$<TARGET_FILE:${item}>")
				get_target_property(deps "${item}" LINK_LIBRARIES)
				if(deps)
					list(APPEND queue ${deps})
				endif()
			endif()

			get_target_property(interface_deps "${item}" INTERFACE_LINK_LIBRARIES)
			if(interface_deps)
				list(APPEND queue ${interface_deps})
			endif()
		elseif(IS_ABSOLUTE "${item}" AND item MATCHES "\\.a$")
			list(APPEND libs "${item}")
		elseif(item MATCHES "\\.framework$")
			get_filename_component(name "${item}" NAME_WE)
			list(APPEND frameworks "${name}")
		endif()
		# Bare names such as "dl" or "pthread" come from the SDK and need nothing here.
	endwhile()

	list(REMOVE_DUPLICATES libs)
	list(REMOVE_DUPLICATES frameworks)
	set(${out_libs} "${libs}" PARENT_SCOPE)
	set(${out_frameworks} "${frameworks}" PARENT_SCOPE)
endfunction()

# Runs once every target in the tree exists, so the whole link graph can be walked.
function(vion_bridge_finalize)
	vion_collect_static_libraries(vita3k VION_LIBS VION_FOUND_FRAMEWORKS)

	set(frameworks ${VION_BRIDGE_SYSTEM_FRAMEWORKS} ${VION_FOUND_FRAMEWORKS})
	list(REMOVE_DUPLICATES frameworks)
	list(SORT frameworks)

	list(LENGTH VION_LIBS lib_count)
	message(STATUS "VionBridge: merging ${lib_count} static libraries for ${VION_BRIDGE_SDK}")

	set(merged "${VION_BRIDGE_OUTPUT_DIR}/lib/libVionBridge.a")
	set(package "${VION_BRIDGE_OUTPUT_DIR}/package")

	# The archives go straight on the command line: the Xcode generator only expands
	# $(EFFECTIVE_PLATFORM_NAME) in $<TARGET_FILE:...> inside build commands, not in generated files.
	add_custom_target(VionBridge ALL
		COMMAND ${CMAKE_COMMAND} -E make_directory "${VION_BRIDGE_OUTPUT_DIR}/lib"
		COMMAND ${CMAKE_COMMAND} -E rm -f "${merged}"
		COMMAND xcrun -sdk ${VION_BRIDGE_SDK} libtool -static -no_warning_for_no_symbols
			-o "${merged}" ${VION_LIBS}
		COMMENT "Merging the Vion bridge and its static dependencies into libVionBridge.a"
		COMMAND_EXPAND_LISTS
		VERBATIM)
	foreach(lib IN LISTS VION_LIBS)
		if(lib MATCHES "^\\$<TARGET_FILE:(.+)>$")
			add_dependencies(VionBridge "${CMAKE_MATCH_1}")
		endif()
	endforeach()

	# Linker flags for the host app, as an .xcconfig it can base a target or config on.
	set(ldflags "")
	foreach(fw IN LISTS frameworks)
		string(APPEND ldflags " -framework ${fw}")
	endforeach()
	foreach(sl IN LISTS VION_BRIDGE_SYSTEM_LIBRARIES)
		string(APPEND ldflags " -l${sl}")
	endforeach()
	configure_file("${VION_BRIDGE_DIR}/VionBridge.xcconfig.in" "${VION_BRIDGE_OUTPUT_DIR}/VionBridge.xcconfig" @ONLY)

	set(ffmpeg_dir "${CMAKE_BINARY_DIR}/external/ffmpeg/lib")
	set(ffmpeg_commands "")
	foreach(component avformat avcodec swscale avutil avfilter swresample)
		list(APPEND ffmpeg_commands
			COMMAND ${CMAKE_COMMAND} -E copy_directory "${ffmpeg_dir}/lib${component}.xcframework"
				"${package}/Frameworks/lib${component}.xcframework")
	endforeach()

	add_custom_target(VionBridgePackage
		COMMAND ${CMAKE_COMMAND} -E rm -rf "${package}"
		COMMAND ${CMAKE_COMMAND} -E make_directory "${package}/lib" "${package}/include" "${package}/Frameworks" "${package}/Resources"
		COMMAND ${CMAKE_COMMAND} -E copy "${merged}" "${package}/lib/libVionBridge.a"
		COMMAND ${CMAKE_COMMAND} -E copy_directory "${VION_BRIDGE_PUBLIC_INCLUDE}" "${package}/include"
		COMMAND ${CMAKE_COMMAND} -E copy_directory "${MOLTENVK_XCFRAMEWORK}" "${package}/Frameworks/MoltenVK.xcframework"
		${ffmpeg_commands}
		COMMAND ${CMAKE_COMMAND} -E copy_directory "${VION_BRIDGE_DIR}/Resources" "${package}/Resources"
		COMMAND ${CMAKE_COMMAND} -E copy "${VION_BRIDGE_OUTPUT_DIR}/VionBridge.xcconfig" "${package}/VionBridge.xcconfig"
		COMMAND ${CMAKE_COMMAND} -E copy "${VION_BRIDGE_DIR}/README.md" "${package}/README.md"
		COMMAND ${CMAKE_COMMAND} -E copy "${VION_BRIDGE_DIR}/VionBridge.entitlements" "${package}/VionBridge.entitlements"
		COMMENT "Collecting the Vion bridge package in ${package}"
		VERBATIM)
	add_dependencies(VionBridgePackage VionBridge)
endfunction()

# MOLTENVK_XCFRAMEWORK is set by external/CMakeLists.txt in the top-level scope.
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL vion_bridge_finalize)
