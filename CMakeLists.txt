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
# The probe, plus a status screen on the board's 1.14" ST7789. The panel driver
# is commander's (modules/display/), so this build compiles a few files from a
# commander checkout rather than carrying its own copy of an ST7789 driver.
# Point COMMANDER_PATH at it; the default is the usual sibling location.
option (PROBE_ON_GEEK "Compile firmware for the Waveshare RP2350-GEEK (with LCD)" OFF)
if (PROBE_ON_GEEK)
    if (NOT DEFINED COMMANDER_PATH)
        if (DEFINED ENV{COMMANDER_PATH})
            set(COMMANDER_PATH $ENV{COMMANDER_PATH})
        else()
            set(COMMANDER_PATH $ENV{HOME}/github/commander)
        endif()
    endif()
    if (NOT EXISTS ${COMMANDER_PATH}/modules/display/St7789Module.h)
        message(FATAL_ERROR
            "PROBE_ON_GEEK needs a commander checkout with modules/display/ "
            "(looked in '${COMMANDER_PATH}'). Set -DCOMMANDER_PATH=<path>.")
    endif()

    target_compile_definitions(debugprobe PRIVATE PROBE_ON_GEEK=1)
    target_sources(debugprobe PRIVATE
            src/target_status.c
            src/status_display.cpp
            # Our DAP_ProcessVendorCommand, replacing the submodule's stub so the
            # submodule stays pristine (see src/dap_vendor_geek.c).
            src/dap_vendor_geek.c
            # commander: the C HAL the display driver talks to, and the command
            # registry its module base references.
            ${COMMANDER_PATH}/hal/pico/hal.cpp
            ${COMMANDER_PATH}/core/CommandRegistry.cpp
    )
    target_include_directories(debugprobe PRIVATE
            ${COMMANDER_PATH}
            ${COMMANDER_PATH}/include
    )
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
