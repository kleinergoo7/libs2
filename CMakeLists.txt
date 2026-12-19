cmake_minimum_required(VERSION 3.20)

project(libs2
    VERSION 0.1.0
    DESCRIPTION "Independent Source 2 asset loading library"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(LIBS2_BUILD_TESTS "Build libs2 tests" ON)
option(LIBS2_BUILD_TOOLS "Build libs2 command line tools" ON)
option(LIBS2_BUILD_VIEWER "Build the standalone OpenGL viewer" ON)
option(LIBS2_BUILD_FUZZERS "Build libFuzzer targets (Clang only)" OFF)
option(LIBS2_BUILD_O3DE_ADAPTER "Build the O3DE engine adapter (requires O3DE_DIR)" OFF)
set(O3DE_DIR "" CACHE PATH "Path to an O3DE engine tree (only for LIBS2_BUILD_O3DE_ADAPTER)")
option(LIBS2_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(LIBS2_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

set(LIBS2_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libs2/include"
    CACHE PATH "Public headers directory")

set(LIBS2_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libs2/third_party")

if(LIBS2_ENABLE_SANITIZERS)
    if(MSVC)
        message(WARNING "LIBS2_ENABLE_SANITIZERS is not supported with MSVC in this project")
    else()
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Libs2Helpers)

find_library(S2_ZSTD_LIBRARY NAMES zstd REQUIRED)

if(LIBS2_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(libs2)

if(LIBS2_BUILD_O3DE_ADAPTER)
    add_subdirectory(adapters/o3de)
endif()

if(LIBS2_BUILD_TOOLS)
    add_subdirectory(tools)
endif()
