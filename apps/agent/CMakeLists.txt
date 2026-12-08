# The reference agent: a gamepad and the keyboard on this computer drive a board. MIT License.
# Built where SDL3 is found: vcpkg.json names it for Windows (CMakePresets.json), Linux takes the
# system's (libsdl3-dev).
find_package(SDL3 CONFIG QUIET)
if(NOT SDL3_FOUND)
    if(DS5E_REQUIRE_AGENT)
        message(FATAL_ERROR "SDL3 not found, and DS5E_REQUIRE_AGENT asks for ds5e-agent")
    endif()
    message(STATUS "SDL3 not found: ds5e-agent is not built")
    return()
endif()

add_executable(ds5e_agent main.cpp)
set_target_properties(ds5e_agent PROPERTIES OUTPUT_NAME ds5e-agent)
target_link_libraries(ds5e_agent PRIVATE ds5e::sdk SDL3::SDL3)
ds5e_warnings(ds5e_agent)

# It starts and lists its keyboard presets: no window, gamepad or network needed.
if(BUILD_TESTING)
    add_test(NAME ds5e_agent_starts COMMAND ds5e_agent --list-keys)
endif()
