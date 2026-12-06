# RTE - Runtime Texture Enhancement
# Copyright (C) 2026 Press5elect
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
#
# rte_core: a static library, no Vulkan, no third-party code (the emulators link it into their
# own titles; nothing is loaded at run time).
#
#   cmake -S . -B build -G Ninja && ninja -C build && ctest --test-dir build
#   -DRTE_HAKUX_DIR=<hakuX tree with OGBox's ps5.patch>   adds the parity test against OGBox's
#                                                          tex/texup.h (byte for byte)
cmake_minimum_required(VERSION 3.20)
project(RTE VERSION 0.1.0 LANGUAGES C CXX)

option(RTE_TESTS "Build the host tests" ${PROJECT_IS_TOP_LEVEL})
option(RTE_WERROR "Warnings are errors" ${PROJECT_IS_TOP_LEVEL})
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
    src/rte_c.cpp
    src/scaler.cpp
    src/scheduler.cpp)
add_library(rte::core ALIAS rte_core)
target_include_directories(rte_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(rte_core PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion>
    $<$<AND:$<BOOL:${RTE_WERROR}>,$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>>:-Werror>)
# The references round as written (rte/reference.h): no fused multiply-adds
set_source_files_properties(src/reference.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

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
