# The interpreter backend runs the guest code with no JIT. It is always built. VITA3K_NO_JIT (declared
# in the top CMakeLists.txt) leaves Dynarmic out, so the build has no code that needs writable and
# executable memory, which iOS and iPadOS don't allow.

set(SOURCE_LIST
include/cpu/arm.h
include/cpu/state.h
include/cpu/common.h
include/cpu/impl/interpreter_cpu.h
include/cpu/disasm/functions.h
include/cpu/disasm/state.h

src/arm.cpp
src/disasm.cpp
src/cpu.cpp
src/interpreter_cpu.cpp

src/interp/alu.h
src/interp/core.h
src/interp/decode.h
src/interp/fp.h
src/interp/core.cpp
src/interp/decode_arm.cpp
src/interp/decode_thumb.cpp
src/interp/exec.cpp
src/interp/vfp.cpp
src/interp/neon.cpp
)

if(NOT VITA3K_NO_JIT)
	list(APPEND SOURCE_LIST
	include/cpu/impl/dynarmic_cpu.h
	src/dynarmic_cpu.cpp
	)
endif()

add_library(
cpu
STATIC
${SOURCE_LIST}
)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${SOURCE_LIST})

target_include_directories(cpu PUBLIC include)
target_link_libraries(cpu PUBLIC mem util)
target_link_libraries(cpu PRIVATE capstone)

if(VITA3K_NO_JIT)
	target_compile_definitions(cpu PUBLIC VITA3K_NO_JIT=1)
else()
	target_link_libraries(cpu PRIVATE dynarmic merry::mcl)
endif()

if(NOT ANDROID AND NOT IOS AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
	# Runs guest programs through the interpreter backend on a real MemState
	add_executable(cpu-interpreter-tests tests/interp/e2e.cpp)
	target_link_libraries(cpu-interpreter-tests PRIVATE cpu mem util)
	add_test(NAME cpu-interpreter COMMAND cpu-interpreter-tests)
endif()
