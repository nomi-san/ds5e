# The board's sans-IO IPv4 stack, built on the host for its tests; the firmware builds it with
# PlatformIO (library.json). MIT License.

add_library(ds5e_net STATIC src/net.cpp)
add_library(ds5e::net ALIAS ds5e_net)
target_include_directories(ds5e_net PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ds5e_net PUBLIC ds5e::protocol)
# C++17 like the firmware build.
set_target_properties(ds5e_net PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
ds5e_strict_warnings(ds5e_net)

if(BUILD_TESTING)
    add_executable(ds5e_net_tests tests/net_test.cpp)
    target_link_libraries(ds5e_net_tests PRIVATE ds5e::net ds5e_test_main)
    set_target_properties(ds5e_net_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    ds5e_warnings(ds5e_net_tests)
    add_test(NAME ds5e_net COMMAND ds5e_net_tests)
endif()
