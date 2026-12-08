add_library(ds5e_sdk src/version.cpp)
add_library(ds5e::sdk ALIAS ds5e_sdk)
target_include_directories(ds5e_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ds5e_sdk PUBLIC ds5e::protocol)
target_compile_definitions(ds5e_sdk PRIVATE
    DS5E_SDK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    DS5E_SDK_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    DS5E_SDK_VERSION_PATCH=${PROJECT_VERSION_PATCH})
if(MSVC)
    target_compile_options(ds5e_sdk PRIVATE /W4 /permissive-)
else()
    target_compile_options(ds5e_sdk PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
    add_executable(ds5e_protocol_test tests/protocol_test.cpp tests/protocol_c_check.c)
    target_link_libraries(ds5e_protocol_test PRIVATE ds5e::protocol)
    add_test(NAME protocol_layout COMMAND ds5e_protocol_test)
endif()
