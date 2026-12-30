cmake_minimum_required(VERSION 3.20)
project(NESRecompVisualRemixTests C CXX)

# Tests of the optional Visual Remix adapter (runner/cyc/cyc_remix.c,
# docs/VISUAL_REMIX.md). This directory is the opt-in: it turns the option on
# for its own build tree and needs external/shared-cores/recomp-remix-api.
#
#   visual_remix_capture  a recording core and the real machine: what the
#                         adapter submits, and that it submits nothing idle
#   visual_remix_stub     the public stub: notice path, version text untouched
#   visual_remix_sample   the public sample core: good and malformed packs
#   visual_remix_mods     the real mod runtime end to end, sample core
#   visual_remix_refused  an executable without the adapter refuses the package
#   visual_remix_core     the adapter test against RECOMP_REMIX_CORE_DIR, if set

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(NESRECOMP_ENABLE_VISUAL_REMIX
    "Build the optional Visual Remix presentation adapter into windowed games with mods" ON)
if(NOT NESRECOMP_ENABLE_VISUAL_REMIX)
    message(FATAL_ERROR "tests/visual_remix tests the adapter: configure it with NESRECOMP_ENABLE_VISUAL_REMIX=ON")
endif()

get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${_root}/runner/cyc/cyc.cmake")

# The machine without a host or a generated program (as cyc_video_test links
# it): the adapter reads the frame through cyc_render.h and cyc_core.h.
set(_cyc "${NESRECOMP_CYC_DIR}")
set(_machine
    "${_cyc}/cyc_video.c" "${_cyc}/cyc_render.c" "${_cyc}/cpu6502.c" "${_cyc}/cpu6502_interp.c"
    "${_cyc}/hw_machine.c" "${_cyc}/hw_mapper.c" "${_cyc}/vendor/emu2413/emu2413.c"
    "${_cyc}/hw_ppu.c" "${_cyc}/hw_apu.c" "${_cyc}/hw_palette.c" "${_cyc}/cyc_trace.c" "${_cyc}/cyc_ring.c"
    ${NESRECOMP_CYC_SCHEDULER_SOURCES} "${_cyc}/cyc_native_none.c" ${NESRECOMP_DISK_SOURCES})
if(NOT NESRECOMP_DISK_SOURCES)
    list(APPEND _machine "${_cyc}/cyc_disk_none.c")
endif()
add_library(visual_remix_machine STATIC ${_machine})
target_include_directories(visual_remix_machine PUBLIC ${NESRECOMP_CYC_INCLUDE_DIRS})
target_link_libraries(visual_remix_machine PUBLIC ${NESRECOMP_CYC_LIBRARIES})
if(MSVC)
    target_compile_definitions(visual_remix_machine PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

enable_testing()

# Each test compiles the adapter itself against one core.
function(_remix_test target source core)
    add_executable(${target} "${source}" "${NESRECOMP_REMIX_ADAPTER_SOURCE}" ${ARGN})
    target_compile_definitions(${target} PRIVATE NESRECOMP_VISUAL_REMIX=1
        "RRMX_TEST_EXAMPLES_DIR=\"${NESRECOMP_REMIX_API_ROOT}/examples\"")
    target_link_libraries(${target} PRIVATE visual_remix_machine ${core})
    if(MSVC)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
endfunction()

# The capture test brings its own recording core.
_remix_test(visual_remix_capture_test remix_capture_test.c recomp-remix-api::headers)
add_test(NAME visual_remix_capture COMMAND visual_remix_capture_test)

_remix_test(visual_remix_stub_test remix_adapter_test.c recomp-remix-api::stub)
target_compile_definitions(visual_remix_stub_test PRIVATE RRMX_TEST_CORE=0 "RRMX_TEST_CORE_NAME=\"stub\"")
add_test(NAME visual_remix_stub COMMAND visual_remix_stub_test)

_remix_test(visual_remix_sample_test remix_adapter_test.c recomp-remix-api::sample_core)
target_compile_definitions(visual_remix_sample_test PRIVATE RRMX_TEST_CORE=1 "RRMX_TEST_CORE_NAME=\"sample\"")
add_test(NAME visual_remix_sample COMMAND visual_remix_sample_test)

# End to end through the real mod runtime: package on disk, enable, commit.
set(_mods "${_root}/runner/src/mod_runtime.cpp" "${_root}/runner/src/crc32.c")
_remix_test(visual_remix_mods_test remix_mod_runtime_test.cpp recomp-remix-api::sample_core ${_mods})
target_compile_definitions(visual_remix_mods_test PRIVATE RRMX_TEST_WITH_ADAPTER=1 "RRMX_TEST_NAME=\"sample\""
    NESRECOMP_ENABLE_MODS=1 "CYC_MOD_GAME_ID=\"example-game-us\"")
add_test(NAME visual_remix_mods COMMAND visual_remix_mods_test)

# The same package in an executable built without the adapter.
add_executable(visual_remix_refused_test remix_mod_runtime_test.cpp ${_mods})
target_include_directories(visual_remix_refused_test PRIVATE "${_root}/runner/include")
target_compile_definitions(visual_remix_refused_test PRIVATE RRMX_TEST_WITH_ADAPTER=0 "RRMX_TEST_NAME=\"refused\""
    NESRECOMP_ENABLE_MODS=1 "RRMX_TEST_EXAMPLES_DIR=\"${NESRECOMP_REMIX_API_ROOT}/examples\"")
if(MSVC)
    target_compile_options(visual_remix_refused_test PRIVATE /utf-8)
endif()
add_test(NAME visual_remix_refused COMMAND visual_remix_refused_test)

if(RECOMP_REMIX_CORE_DIR)
    _remix_test(visual_remix_core_test remix_adapter_test.c recomp-remix-core::core)
    target_compile_definitions(visual_remix_core_test PRIVATE RRMX_TEST_CORE=2 "RRMX_TEST_CORE_NAME=\"core\"")
    add_test(NAME visual_remix_core COMMAND visual_remix_core_test)
endif()
