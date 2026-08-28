cmake_minimum_required(VERSION 3.12)

include(pico_sdk_import.cmake)

# The bundled freertos submodule is V10.4.0, which ships an RP2040 port but no
# RP2350 one, so an RP2350 build needs a newer kernel: set $FREERTOS_KERNEL_PATH
# (the Pico SDK convention) and it will be used instead of the submodule.
if (NOT DEFINED ENV{FREERTOS_KERNEL_PATH})
    set(FREERTOS_KERNEL_PATH ${CMAKE_CURRENT_LIST_DIR}/freertos)
endif()
include(FreeRTOS_Kernel_import.cmake)

project(debugprobe)

pico_sdk_init()

if (${PICO_SDK_VERSION_MAJOR} LESS 2)
	message(SEND_ERROR "Version 2 of the Pico SDK is required to compile this project. Please update your installation at ${PICO_SDK_PATH}")
endif ()

add_executable(debugprobe
        src/probe_config.c
        src/main.c
        src/usb_descriptors.c
        src/probe.c
        src/cdc_uart.c
        src/get_serial.c
        src/sw_dp_pio.c
        src/tusb_edpt_handler.c
)

target_sources(debugprobe PRIVATE
        CMSIS_5/CMSIS/DAP/Firmware/Source/DAP.c
        CMSIS_5/CMSIS/DAP/Firmware/Source/JTAG_DP.c
        $<$<NOT:$<BOOL:${PROBE_ON_GEEK}>>:${CMAKE_CURRENT_LIST_DIR}/CMSIS_5/CMSIS/DAP/Firmware/Source/DAP_vendor.c>
        CMSIS_5/CMSIS/DAP/Firmware/Source/SWO.c
        #CMSIS_5/CMSIS/DAP/Firmware/Source/SW_DP.c
        )

target_include_directories(debugprobe PRIVATE
        CMSIS_5/CMSIS/DAP/Firmware/Include/
        CMSIS_5/CMSIS/Core/Include/
        include/
        )

target_compile_options(debugprobe PRIVATE -Wall)

pico_generate_pio_header(debugprobe ${CMAKE_CURRENT_LIST_DIR}/src/probe.pio)
pico_generate_pio_header(debugprobe ${CMAKE_CURRENT_LIST_DIR}/src/probe_oen.pio)

target_include_directories(debugprobe PRIVATE src)

target_compile_definitions (debugprobe PRIVATE
	PICO_RP2040_USB_DEVICE_ENUMERATION_FIX=1
)

# ── Waveshare RP2350-GEEK ────────────────────────────────────────────────────
# The probe, plus a status screen on the board's 1.14" ST7789 and a commander
# console on a second USB CDC. commander is an ordinary fetched dependency; the
# panel driver and the shell are its code, composed from cmdr.toml.
option (PROBE_ON_GEEK "Compile firmware for the Waveshare RP2350-GEEK (with LCD)" OFF)
if (PROBE_ON_GEEK)
    target_compile_definitions(debugprobe PRIVATE
            PROBE_ON_GEEK=1
            # We supply hal_uart_* ourselves, over the shell's CDC endpoint —
            # see src/commander_shell.cpp.
            COMMANDER_PICO_UART_EXTERNAL=1
            MAX_COMMANDS=12
    )
    target_sources(debugprobe PRIVATE
            src/target_status.c
            src/status_display.cpp
            # Our DAP_ProcessVendorCommand, replacing the submodule's stub so the
            # submodule stays pristine (see src/dap_vendor_geek.c).
            src/dap_vendor_geek.c
            src/commander_shell.cpp
    )
    # An ordinary consumer dependency: fetched at a pinned tag, overridable for
    # framework development with `cmdr link <path>`. COMMANDER_LIBRARIES_ONLY
    # skips commander's runner — debugprobe already owns main(), FreeRTOS and
    # USB, and the runner would drag in pico_cyw43_arch on a board with no radio.
    include(FetchContent)
    FetchContent_Declare(commander
        GIT_REPOSITORY https://github.com/gbryant/commander.git
        GIT_TAG        v1.1     # release pin — move with `cmdr pin <tag>`
    )
    # Local commander source override — managed by `cmdr link` / `cmdr unlink`.
    include(${CMAKE_SOURCE_DIR}/commander_local.cmake OPTIONAL)
    set(COMMANDER_LIBRARIES_ONLY ON CACHE BOOL "" FORCE)
    # With no runner, commander's HAL compiles against OUR scheduler config.
    set(COMMANDER_FREERTOS_CONFIG_DIR ${CMAKE_CURRENT_LIST_DIR}/src CACHE PATH "" FORCE)
    # We put the shell on our own USB endpoint, so we supply hal_uart_* — see
    # src/commander_shell.cpp. This also routes module streams there.
    set(COMMANDER_PICO_UART_EXTERNAL ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(commander)
    target_link_libraries(debugprobe PRIVATE
            commander::core
            commander::modules
            commander::hal_pico
            commander::transport_uart
    )
    target_include_directories(debugprobe PRIVATE ${CMAKE_CURRENT_LIST_DIR})
    # commander's HAL is one translation unit covering i2c/spi/adc/pwm, so the
    # build needs all of their headers even though the display only uses SPI+PWM.
    target_link_libraries(debugprobe PRIVATE
            pico_bootrom
            hardware_spi
            hardware_pwm
            hardware_adc
            hardware_i2c
    )
    set_target_properties(debugprobe PROPERTIES OUTPUT_NAME "debugprobe_geek")
endif ()

option (DEBUG_ON_PICO "Compile firmware for the Pico instead of Debug Probe" OFF)
if (DEBUG_ON_PICO)
    target_compile_definitions (debugprobe PRIVATE
	DEBUG_ON_PICO=1
    )
    if (PICO_BOARD STREQUAL "pico")
        set_target_properties(debugprobe PROPERTIES
            OUTPUT_NAME "debugprobe_on_pico"
        )
    elseif (PICO_BOARD STREQUAL "pico2")
        set_target_properties(debugprobe PROPERTIES
            OUTPUT_NAME "debugprobe_on_pico2"
        )
    else ()
        error("Unsupported board ${PICO_BOARD}" PICO_BOARD)
    endif ()
endif ()


target_link_libraries(debugprobe PRIVATE
        pico_multicore
        pico_stdlib
        pico_unique_id
        tinyusb_device
        tinyusb_board
        hardware_pio
        FreeRTOS-Kernel
        FreeRTOS-Kernel-Heap1
)

pico_set_binary_type(debugprobe copy_to_ram)

pico_add_extra_outputs(debugprobe)
