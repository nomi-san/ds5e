find_package(Threads REQUIRED)

add_library(ds5e_sdk
    src/clock.cpp
    src/discover.cpp
    src/hid.cpp
    src/host.cpp
    src/io_thread.cpp
    src/keyboard.cpp
    src/net.cpp
    src/output_report.cpp
    src/pad.cpp
    src/random.cpp
    src/setup_client.cpp
    src/version.cpp
    src/virtual_board.cpp)
add_library(ds5e::sdk ALIAS ds5e_sdk)
target_include_directories(ds5e_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ds5e_sdk PUBLIC ds5e::protocol Threads::Threads)
if(WIN32)
    target_link_libraries(ds5e_sdk PRIVATE ws2_32 winmm bcrypt hid setupapi)
endif()
target_compile_definitions(ds5e_sdk PRIVATE
    DS5E_SDK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    DS5E_SDK_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    DS5E_SDK_VERSION_PATCH=${PROJECT_VERSION_PATCH})
ds5e_strict_warnings(ds5e_sdk)

if(BUILD_TESTING)
    add_executable(ds5e_sdk_tests
        tests/platform_test.cpp
        tests/host_test.cpp
        tests/input_test.cpp
        tests/setup_client_test.cpp)
    target_link_libraries(ds5e_sdk_tests PRIVATE ds5e::sdk ds5e_test_main)
    ds5e_warnings(ds5e_sdk_tests)
    add_test(NAME ds5e_sdk COMMAND ds5e_sdk_tests)
    set_tests_properties(ds5e_sdk PROPERTIES TIMEOUT 120)
endif()
