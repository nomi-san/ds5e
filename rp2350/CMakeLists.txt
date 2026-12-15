# ds5e firmware for RP2350 (Pico 2 + W5500 SPI Ethernet + PIO-USB host). MIT License.
cmake_minimum_required(VERSION 3.25)

set(PICO_BOARD pico2 CACHE STRING "Pico SDK board target")
set(PICO_PLATFORM rp2350 CACHE STRING "Pico SDK platform target")

if(NOT DEFINED PICO_SDK_PATH AND DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH "$ENV{PICO_SDK_PATH}" CACHE PATH "Path to the Raspberry Pi Pico SDK")
endif()
if(NOT PICO_SDK_PATH)
    message(FATAL_ERROR "Set PICO_SDK_PATH (CMake cache variable or environment variable) to a Pico SDK 2.x tree.")
endif()

if(NOT DEFINED PICO_PIO_USB_PATH AND DEFINED ENV{PICO_PIO_USB_PATH})
    set(PICO_PIO_USB_PATH "$ENV{PICO_PIO_USB_PATH}" CACHE PATH "Path to Pico-PIO-USB")
endif()
if(NOT PICO_PIO_USB_PATH)
    message(FATAL_ERROR "Set PICO_PIO_USB_PATH (CMake cache variable or environment variable) to a Pico-PIO-USB tree.")
endif()

include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")

project(ds5e_rp2350
    VERSION 0.1.0
    DESCRIPTION "ds5e DualSense Ethernet bridge firmware for RP2350"
    LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DS5E_WERROR "Treat firmware warnings as errors" OFF)
option(DS5E_FORCE_SETUP_MODE "Start in USB setup mode even if a DualSense is attached" OFF)
option(DS5E_ASSUME_AUTH_PAD "Start in normal mode even if no DualSense attaches at boot" OFF)
option(DS5E_RIGHT_LED "Leave USB input in pass-through and drive onboard LED from remote D-pad Right" OFF)

# Optional static IPv4 configuration used only when flash holds no stored setup record.
set(DS5E_DEV_IP "" CACHE STRING "Optional bring-up IPv4 address when flash is empty")
set(DS5E_DEV_MASK "255.255.255.0" CACHE STRING "Optional bring-up IPv4 netmask")
set(DS5E_DEV_GW "" CACHE STRING "Optional bring-up IPv4 gateway")

pico_sdk_init()

if(NOT TARGET tinyusb_pico_pio_usb)
    message(FATAL_ERROR "tinyusb_pico_pio_usb target was not created; verify PICO_PIO_USB_PATH=${PICO_PIO_USB_PATH}")
endif()

# Shared warning helpers expected by ../protocol and ../firmware/lib/net.
function(ds5e_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    if(DS5E_WERROR)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
endfunction()

function(ds5e_strict_warnings target)
    ds5e_warnings(${target})
    target_compile_options(${target} PRIVATE -Wconversion -Wsign-conversion -Wcast-align -Wold-style-cast)
endfunction()

# Pull in the shared sans-IO protocol core and IPv4 stack directly without building host tests.
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../protocol" "${CMAKE_CURRENT_BINARY_DIR}/protocol")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../firmware/lib/net" "${CMAKE_CURRENT_BINARY_DIR}/net")

set(DS5E_RP2350_SOURCES
    src/auth_pad.cpp
    src/console.cpp
    src/ds5_mirror.cpp
    src/entropy.cpp
    src/host_link.cpp
    src/identity.cpp
    src/main.cpp
    src/network.cpp
    src/setup_mode.cpp
    src/storage.cpp
    src/usb_device.cpp
    src/w5500.cpp)

add_executable(ds5e_rp2350 ${DS5E_RP2350_SOURCES})

target_include_directories(ds5e_rp2350 PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src")
target_include_directories(ds5e_rp2350 SYSTEM PRIVATE
    "${PICO_TINYUSB_PATH}/src"
    "${PICO_PIO_USB_PATH}/src")
target_link_libraries(ds5e_rp2350 PRIVATE
    ds5e::protocol
    ds5e::net
    pico_stdlib
    pico_multicore
    pico_unique_id
    pico_bootrom
    pico_rand
    hardware_clocks
    hardware_flash
    hardware_irq
    hardware_resets
    hardware_spi
    hardware_uart
    hardware_watchdog
    tinyusb_host
    tinyusb_pico_pio_usb)

# Apply strict warnings only to our firmware sources, leaving Pico SDK / TinyUSB C sources at SDK defaults.
set(DS5E_FW_WARN_FLAGS -Wall -Wextra -Wpedantic -Wshadow)
if(DS5E_WERROR)
    list(APPEND DS5E_FW_WARN_FLAGS -Werror)
endif()
set_source_files_properties(${DS5E_RP2350_SOURCES} PROPERTIES COMPILE_OPTIONS "${DS5E_FW_WARN_FLAGS}")

pico_enable_stdio_usb(ds5e_rp2350 0)
pico_enable_stdio_uart(ds5e_rp2350 0)

if(DS5E_DEV_IP)
    target_compile_definitions(ds5e_rp2350 PRIVATE
        DS5E_DEV_IP_STR="${DS5E_DEV_IP}"
        DS5E_DEV_MASK_STR="${DS5E_DEV_MASK}"
        DS5E_DEV_GW_STR="${DS5E_DEV_GW}")
endif()
if(DS5E_FORCE_SETUP_MODE)
    target_compile_definitions(ds5e_rp2350 PRIVATE DS5E_FORCE_SETUP_MODE=1)
endif()
if(DS5E_ASSUME_AUTH_PAD)
    target_compile_definitions(ds5e_rp2350 PRIVATE DS5E_ASSUME_AUTH_PAD=1)
endif()
if(DS5E_RIGHT_LED)
    target_compile_definitions(ds5e_rp2350 PRIVATE DS5E_RIGHT_LED=1)
endif()

pico_add_extra_outputs(ds5e_rp2350)
