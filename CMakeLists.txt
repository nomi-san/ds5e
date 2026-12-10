# ds5e host side: protocol core, SDK, command-line tool and agent, plus the board's network stack
# for its tests. MIT License.
cmake_minimum_required(VERSION 3.25)
project(ds5e
    VERSION 0.1.0
    DESCRIPTION "Host SDK and tools for ds5e boards"
    LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DS5E_WERROR "Treat compiler warnings as errors" OFF)
option(DS5E_REQUIRE_AGENT "Fail when SDL3 is missing rather than leave ds5e-agent out" OFF)

# The static C runtime on Windows: the programs need nothing installed beside them, and the static
# vcpkg triplet (vcpkg.json, CMakePresets.json) builds SDL3 the same way.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(CTest)

# Windows headers without their rarely used parts and without the min and max macros.
if(WIN32)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

# Warning sets: ds5e_warnings for all code, ds5e_strict_warnings adds conversion checks.
function(ds5e_warnings target)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE /W4 $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
        if(DS5E_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
        if(DS5E_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

function(ds5e_strict_warnings target)
    ds5e_warnings(${target})
    if(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE -Wconversion -Wsign-conversion -Wcast-align -Wold-style-cast)
    endif()
endfunction()

add_subdirectory(protocol)
add_subdirectory(firmware/lib/net)
add_subdirectory(sdk)
add_subdirectory(apps/ds5e)
add_subdirectory(apps/agent)
