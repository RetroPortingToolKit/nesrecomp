# Optional Visual Remix presentation adapter (recomp-remix-api).
#
# Off by default. A build without this option contains none of the adapter,
# needs no extra submodule and behaves exactly as before. With it, the adapter
# stays inert until the player enables a data-only .nesmod package that names
# the trusted plugin "nesrecomp.visual_remix". See docs/VISUAL_REMIX.md.
include_guard(GLOBAL)
option(NESRECOMP_ENABLE_VISUAL_REMIX
    "Build the optional Visual Remix presentation adapter into windowed games with mods" OFF)
set(RECOMP_REMIX_CORE_DIR "" CACHE PATH
    "Optional path to a separately distributed recomp-remix-core checkout (empty links the public stub)")
option(NESRECOMP_REMIX_USE_SAMPLE_CORE
    "Link the small public recomp-remix-api sample core instead of the stub (public tests only)" OFF)
if(NOT NESRECOMP_ENABLE_VISUAL_REMIX)
    return()
endif()

get_filename_component(_nes_remix_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
# Beside the other shared cores, but never one of the required providers
# (NesSharedRuntime.cmake): only this option reads it.
set(NESRECOMP_REMIX_API_ROOT "${_nes_remix_root}/external/shared-cores/recomp-remix-api")
set(NESRECOMP_REMIX_ADAPTER_SOURCE "${_nes_remix_root}/runner/cyc/cyc_remix.c")
if(NOT TARGET recomp-remix-api::headers)
    if(NOT EXISTS "${NESRECOMP_REMIX_API_ROOT}/CMakeLists.txt")
        message(FATAL_ERROR
            "Missing recomp-remix-api submodule at '${NESRECOMP_REMIX_API_ROOT}'. Run "
            "`git submodule update --init external/shared-cores/recomp-remix-api` in the nesrecomp "
            "checkout and re-configure.")
    endif()
    # The API project's own tests stay out of this build; the sample core is
    # only compiled when something links it.
    set(_nes_remix_had_testing FALSE)
    if(DEFINED BUILD_TESTING)
        set(_nes_remix_had_testing TRUE)
        set(_nes_remix_saved_testing "${BUILD_TESTING}")
    endif()
    set(BUILD_TESTING OFF)
    set(RECOMP_REMIX_API_BUILD_SAMPLE ON CACHE BOOL "" FORCE)
    add_subdirectory("${NESRECOMP_REMIX_API_ROOT}" "${CMAKE_BINARY_DIR}/shared/remix-api" EXCLUDE_FROM_ALL)
    if(_nes_remix_had_testing)
        set(BUILD_TESTING "${_nes_remix_saved_testing}")
    else()
        unset(BUILD_TESTING)
    endif()
endif()

if(NOT TARGET nesrecomp_remix_impl)
    add_library(nesrecomp_remix_impl INTERFACE)
    if(RECOMP_REMIX_CORE_DIR)
        if(NOT EXISTS "${RECOMP_REMIX_CORE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "RECOMP_REMIX_CORE_DIR='${RECOMP_REMIX_CORE_DIR}' does not contain CMakeLists.txt")
        endif()
        if(NOT TARGET recomp-remix-core::core)
            set(RECOMP_REMIX_BUILD_PURPOSE "player" CACHE STRING "Build purpose" FORCE)
            set(RECOMP_REMIX_ENABLE_DEV_TOOLS OFF CACHE BOOL "" FORCE)
            add_subdirectory("${RECOMP_REMIX_CORE_DIR}" "${CMAKE_BINARY_DIR}/remix-core" EXCLUDE_FROM_ALL)
        endif()
        target_link_libraries(nesrecomp_remix_impl INTERFACE recomp-remix-core::core)
        message(STATUS "nesrecomp: Visual Remix linked: recomp-remix-core (${RECOMP_REMIX_CORE_DIR})")
    elseif(NESRECOMP_REMIX_USE_SAMPLE_CORE)
        target_link_libraries(nesrecomp_remix_impl INTERFACE recomp-remix-api::sample_core)
        message(STATUS "nesrecomp: Visual Remix linked: recomp-remix-api::sample_core")
    else()
        target_link_libraries(nesrecomp_remix_impl INTERFACE recomp-remix-api::stub)
        message(STATUS "nesrecomp: Visual Remix linked: recomp-remix-api::stub")
    endif()
endif()

# The adapter for one windowed game with the mod runtime: the present hook is
# in the SDL window (cyc_sdl.c) and only a mod package can activate it.
# nesrecomp_add_cycle_game calls this; a headless target is left alone.
function(nesrecomp_cyc_enable_visual_remix target)
    get_target_property(_windowed ${target} NESRECOMP_CYC_SDL)
    if(NOT _windowed)
        return()
    endif()
    target_sources(${target} PRIVATE "${NESRECOMP_REMIX_ADAPTER_SOURCE}")
    target_compile_definitions(${target} PRIVATE NESRECOMP_VISUAL_REMIX=1)
    target_link_libraries(${target} PRIVATE nesrecomp_remix_impl)
endfunction()
