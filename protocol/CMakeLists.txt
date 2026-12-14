# ds5e protocol core: wire codec and sans-IO sessions, shared with the firmware. MIT License.

add_library(ds5e_protocol STATIC
    src/board_session.cpp
    src/discovery.cpp
    src/host_session.cpp
    src/input_report.cpp
    src/nonce.cpp
    src/output_state.cpp
    src/setup.cpp
    src/sha256.cpp
    src/wire.cpp)
add_library(ds5e::protocol ALIAS ds5e_protocol)
target_include_directories(ds5e_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# C++17 like the firmware build, so code that only compiles as C++20 fails here first.
set_target_properties(ds5e_protocol PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_features(ds5e_protocol PUBLIC cxx_std_17)
ds5e_strict_warnings(ds5e_protocol)

if(BUILD_TESTING)
    # The test harness (test.hpp), shared with the SDK's tests.
    add_library(ds5e_test_main STATIC tests/test_main.cpp)
    target_include_directories(ds5e_test_main PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    set_target_properties(ds5e_test_main PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    ds5e_warnings(ds5e_test_main)

    add_executable(ds5e_protocol_tests
        tests/sim.cpp
        tests/sha256_test.cpp
        tests/nonce_test.cpp
        tests/wire_test.cpp
        tests/layout_test.cpp
        tests/layout_c_check.c
        tests/board_test.cpp
        tests/output_state_test.cpp
        tests/input_report_test.cpp
        tests/setup_test.cpp
        tests/host_test.cpp
        tests/session_test.cpp
        tests/discovery_test.cpp)
    target_link_libraries(ds5e_protocol_tests PRIVATE ds5e::protocol ds5e_test_main)
    set_target_properties(ds5e_protocol_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    ds5e_warnings(ds5e_protocol_tests)
    add_test(NAME ds5e_protocol COMMAND ds5e_protocol_tests)
endif()
