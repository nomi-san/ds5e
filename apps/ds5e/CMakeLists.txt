add_executable(ds5e_cli main.cpp)
set_target_properties(ds5e_cli PROPERTIES OUTPUT_NAME ds5e)
target_link_libraries(ds5e_cli PRIVATE ds5e::sdk)
ds5e_warnings(ds5e_cli)
