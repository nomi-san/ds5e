# ds5e host side: protocol definitions, SDK and command-line tool. MIT License.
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

include(CTest)

# Wire definitions, shared with the firmware.
add_library(ds5e_protocol INTERFACE)
add_library(ds5e::protocol ALIAS ds5e_protocol)
target_include_directories(ds5e_protocol INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/protocol/include")

add_subdirectory(sdk)
add_subdirectory(apps/ds5e)
