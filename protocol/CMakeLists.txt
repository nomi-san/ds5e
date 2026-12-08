# ds5e protocol core: wire codec and sans-IO sessions, shared with the firmware. MIT License.

add_library(ds5e_protocol STATIC
    src/board_session.cpp
    src/host_session.cpp
    src/nonce.cpp
    src/sha256.cpp
    src/wire.cpp)
add_library(ds5e::protocol ALIAS ds5e_protocol)
target_include_directories(ds5e_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# C++17 like the firmware build, so code that only compiles as C++20 fails here first.
set_target_properties(ds5e_protocol PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_features(ds5e_protocol PUBLIC cxx_std_17)
ds5e_strict_warnings(ds5e_protocol)

if(BUILD_TESTING)
    add_executable(ds5e_protocol_tests
        tests/test_main.cpp
        tests/sim.cpp
        tests/sha256_test.cpp
        tests/nonce_test.cpp
        tests/wire_test.cpp
        tests/layout_test.cpp
        tests/layout_c_check.c
        tests/board_test.cpp
        tests/host_test.cpp
        tests/session_test.cpp)
    target_link_libraries(ds5e_protocol_tests PRIVATE ds5e::protocol)
    set_target_properties(ds5e_protocol_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    ds5e_warnings(ds5e_protocol_tests)
    add_test(NAME ds5e_protocol COMMAND ds5e_protocol_tests)
endif()
