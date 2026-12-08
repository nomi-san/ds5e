add_library(ds5e_sdk src/version.cpp)
add_library(ds5e::sdk ALIAS ds5e_sdk)
target_include_directories(ds5e_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ds5e_sdk PUBLIC ds5e::protocol)
target_compile_definitions(ds5e_sdk PRIVATE
    DS5E_SDK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    DS5E_SDK_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    DS5E_SDK_VERSION_PATCH=${PROJECT_VERSION_PATCH})
ds5e_warnings(ds5e_sdk)
