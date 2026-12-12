# RTE - Runtime Texture Enhancement
# Copyright (C) 2026 Press5elect
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
#
# rte_core: a static library, no Vulkan, no third-party libraries (the emulators link it into their
# own titles; nothing is loaded at run time).
#
#   cmake -S . -B build -G Ninja && ninja -C build && ctest --test-dir build
#   -DRTE_HAKUX_DIR=<hakuX tree with OGBox's ps5.patch>   adds the parity test against OGBox's
#                                                          tex/texup.h (byte for byte)
cmake_minimum_required(VERSION 3.20)
project(RTE VERSION 0.1.0 LANGUAGES C CXX)

option(RTE_TESTS "Build the host tests" ${PROJECT_IS_TOP_LEVEL})
option(RTE_WERROR "Warnings are errors" ${PROJECT_IS_TOP_LEVEL})
option(RTE_VK "Build rte_vk, the Vulkan backend (needs Vulkan's headers only: no loader is linked)" ON)
option(RTE_GPU_TESTS "Build the GPU tests (needs a Vulkan loader and device; lavapipe in CI)" OFF)
set(RTE_HAKUX_DIR "" CACHE PATH "hakuX tree (OGBox's patch applied) for the parity test")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

add_library(rte_core STATIC
    src/cache.cpp
    src/classifier.cpp
    src/config.cpp
    src/reference.cpp
    src/reference_bc.cpp
    src/reference_fsr.cpp
    src/reference_fsrcnn.cpp
    src/reference_esr.cpp
    src/rte_c.cpp
    src/scaler.cpp
    src/scheduler.cpp
    src/shaders.cpp)
add_library(rte::core ALIAS rte_core)
target_include_directories(rte_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                                   PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# The embedded SPIR-V must be the shaders' as they are: tools/make-spirv.sh records each source's
# SHA-256 in src/spirv/rte_spirv.inc; a shader changed since stops the configure (run the tool).
set(RTE_SHADER_SOURCES rte_common.glsl edge_lanczos2.glsl edge_lanczos2.comp lanczos3.comp easu.comp rcas.comp bc_encode.comp
    copy_level.comp fsrcnn.comp fsrcnn_merge.comp fsrcnn16.comp esr.comp esr_merge.comp xbrz_tables.glsl xbrz.comp)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/src/spirv/rte_spirv.inc RTE_SPIRV_HEAD LIMIT 2048)
foreach(s ${RTE_SHADER_SOURCES})
    set(f ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${f})
    file(SHA256 ${f} h)
    string(FIND "${RTE_SPIRV_HEAD}" "sha256 ${h} shaders/${s}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "src/spirv/rte_spirv.inc is older than shaders/${s}: run tools/make-spirv.sh")
    endif()
endforeach()
target_compile_options(rte_core PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion>
    $<$<AND:$<BOOL:${RTE_WERROR}>,$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>>:-Werror>)
# The references round as written (rte/reference.h): no fused multiply-adds
set_source_files_properties(src/reference.cpp src/reference_fsr.cpp src/reference_fsrcnn.cpp src/reference_esr.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

# rte_vk: the Vulkan backend on the emulator's borrowed device (rte/vk.h, rte/rte_vk.h). Built with
# VK_NO_PROTOTYPES: its functions come from the emulator's getInstanceProcAddr and deviceProc.
# An emulator that has its own Vulkan headers sets RTE_VULKAN_INCLUDE_DIR to them.
set(RTE_VULKAN_INCLUDE_DIR "" CACHE PATH "Vulkan headers for rte_vk (empty: find_package(Vulkan))")
if(RTE_VK AND NOT RTE_VULKAN_INCLUDE_DIR)
    find_package(Vulkan QUIET)
    if(NOT Vulkan_FOUND)
        message(STATUS "RTE: no Vulkan headers found: rte_vk not built (set RTE_VULKAN_INCLUDE_DIR)")
        set(RTE_VK OFF)
    endif()
endif()
if(RTE_VK)
    add_library(rte_vk STATIC src/vk_backend.cpp src/rte_vk_c.cpp)
    add_library(rte::vk ALIAS rte_vk)
    target_link_libraries(rte_vk PUBLIC rte_core)
    if(RTE_VULKAN_INCLUDE_DIR)
        target_include_directories(rte_vk PUBLIC ${RTE_VULKAN_INCLUDE_DIR})
    else()
        find_package(Vulkan REQUIRED)
        target_link_libraries(rte_vk PUBLIC Vulkan::Headers)
    endif()
    target_compile_definitions(rte_vk PRIVATE VK_NO_PROTOTYPES)
    target_compile_options(rte_vk PRIVATE
        $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Wno-missing-field-initializers>
        $<$<AND:$<BOOL:${RTE_WERROR}>,$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>>:-Werror>)
endif()

if(RTE_TESTS)
    enable_testing()
    set(tests config scaler cache scheduler reference)
    foreach(t ${tests})
        add_executable(test_${t} tests/test_${t}.cpp)
        target_link_libraries(test_${t} PRIVATE rte_core)
        target_compile_options(test_${t} PRIVATE -Wall -Wextra $<$<BOOL:${RTE_WERROR}>:-Werror>)
        add_test(NAME ${t} COMMAND test_${t})
    endforeach()
    # The C interface, from C
    add_executable(test_c_api tests/test_c_api.c)
    target_link_libraries(test_c_api PRIVATE rte_core m)
    set_target_properties(test_c_api PROPERTIES LINKER_LANGUAGE CXX)
    target_compile_options(test_c_api PRIVATE -Wall -Wextra $<$<BOOL:${RTE_WERROR}>:-Werror>)
    add_test(NAME c_api COMMAND test_c_api)

    if(RTE_GPU_TESTS)
        # The shaders on a Vulkan device against the CPU references (tests/gpu/test_gpu.cpp). The
        # tolerances: the largest difference a byte the float filters may show, measured on lavapipe.
        find_package(Vulkan REQUIRED)
        set(RTE_GPU_TOL_EDGE 1 CACHE STRING "")
        set(RTE_GPU_TOL_L3 1 CACHE STRING "")
        set(RTE_GPU_TOL_EASU 1 CACHE STRING "")
        set(RTE_GPU_TOL_RCAS 1 CACHE STRING "")
        set(RTE_GPU_TOL_FSRCNN 1 CACHE STRING "")
        set(RTE_GPU_TOL_FSRCNN16 3 CACHE STRING "")   # colour x alpha (fsrcnn16.comp: half precision)
        # xbrz.comp's reference: Zenju's xBRZ 1.8 itself (tests/xbrz/, GPL-3.0), C++20, its warnings its own
        add_library(rte_xbrz_ref STATIC tests/gpu/xbrz_ref.cpp)
        set_target_properties(rte_xbrz_ref PROPERTIES CXX_STANDARD 20)
        target_compile_options(rte_xbrz_ref PRIVATE -w)
        add_executable(test_gpu tests/gpu/test_gpu.cpp)
        target_link_libraries(test_gpu PRIVATE rte_core rte_xbrz_ref Vulkan::Vulkan)
        target_compile_definitions(test_gpu PRIVATE RTE_GPU_TOL_EDGE=${RTE_GPU_TOL_EDGE} RTE_GPU_TOL_L3=${RTE_GPU_TOL_L3}
                                   RTE_GPU_TOL_EASU=${RTE_GPU_TOL_EASU} RTE_GPU_TOL_RCAS=${RTE_GPU_TOL_RCAS}
                                   RTE_GPU_TOL_FSRCNN=${RTE_GPU_TOL_FSRCNN} RTE_GPU_TOL_FSRCNN16=${RTE_GPU_TOL_FSRCNN16})
        # Vulkan structures are written { sType } with the rest zero: the warning is the idiom's
        target_compile_options(test_gpu PRIVATE -Wall -Wextra -Wno-missing-field-initializers $<$<BOOL:${RTE_WERROR}>:-Werror>)
        add_test(NAME gpu COMMAND test_gpu)
        set_tests_properties(gpu PROPERTIES SKIP_RETURN_CODE 77)
        # The backend under a fake emulator (tests/gpu/test_backend.cpp): with the Khronos
        # validation layer installed, synchronization validation runs too
        if(RTE_VK)
            add_executable(test_backend tests/gpu/test_backend.cpp)
            target_link_libraries(test_backend PRIVATE rte_vk rte_xbrz_ref Vulkan::Vulkan)
            target_compile_options(test_backend PRIVATE -Wall -Wextra -Wno-missing-field-initializers $<$<BOOL:${RTE_WERROR}>:-Werror>)
            add_test(NAME backend COMMAND test_backend)
            set_tests_properties(backend PROPERTIES SKIP_RETURN_CODE 77)
        endif()
    endif()

    if(RTE_HAKUX_DIR)
        if(NOT EXISTS ${RTE_HAKUX_DIR}/hw/xbox/hle/tex/texup.h)
            message(FATAL_ERROR "RTE_HAKUX_DIR: no hw/xbox/hle/tex/texup.h in ${RTE_HAKUX_DIR}")
        endif()
        # OGBox's header compiled as C, the same way the references are (no fused multiply-adds)
        add_library(rte_hakux_texup STATIC tests/parity/hakux_texup.c)
        target_include_directories(rte_hakux_texup PRIVATE ${RTE_HAKUX_DIR})
        target_compile_options(rte_hakux_texup PRIVATE -ffp-contract=off)
        add_executable(test_parity tests/parity/test_parity.cpp)
        target_link_libraries(test_parity PRIVATE rte_core rte_hakux_texup m)
        add_test(NAME parity COMMAND test_parity)
    endif()
endif()
