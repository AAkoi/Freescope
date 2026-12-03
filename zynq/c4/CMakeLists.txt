cmake_minimum_required(VERSION 3.20)
project(FreescopeC4 LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(FREESCOPE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(LVGL_SOURCE_DIR "${FREESCOPE_ROOT}/simulator/build-pc2/_deps/lvgl-src" CACHE PATH
    "Read-only LVGL 9.3 source tree")
set(DSP_SOURCE_DIR "${FREESCOPE_ROOT}/dsp/src" CACHE PATH "Read-only DSP source tree")
set(FREERTOS_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/ThirdParty/bsp/freertos10_xilinx_v1_12/src/Source" CACHE PATH
    "Read-only Xilinx FreeRTOS 10.x source tree")
set(XILINX_STANDALONE_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/lib/bsp/standalone_v8_0/src" CACHE PATH
    "Read-only Vitis standalone BSP headers")
set(C4_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated" CACHE PATH
    "Generated C4 CRC header directory")
set(C4_EXPERIMENT "c4_2_scope_fastpath_quad_1gsps" CACHE STRING "C4 experiment name")
option(C4_BUILD_ARM "Build the Cortex-A9 FreeRTOS ELF" ON)

if(C4_EXPERIMENT STREQUAL "c4_0_scope_partial_quad")
    set(C4_VARIANT_ID 0)
elseif(C4_EXPERIMENT STREQUAL "c4_1_scope_direct_quad")
    set(C4_VARIANT_ID 1)
elseif(C4_EXPERIMENT STREQUAL "c4_2_scope_fastpath_quad_1gsps")
    set(C4_VARIANT_ID 2)
elseif(C4_EXPERIMENT STREQUAL "c4_3_scope_fastpath_single_1gsps")
    set(C4_VARIANT_ID 3)
elseif(C4_EXPERIMENT STREQUAL "c4_4_scope_fastpath_live_adc_quad")
    set(C4_VARIANT_ID 4)
else()
    message(FATAL_ERROR "Unknown C4_EXPERIMENT: ${C4_EXPERIMENT}")
endif()

if(C4_VARIANT_ID EQUAL 0)
    set(C4_DIRECT 0)
    set(C4_FASTPATH 0)
else()
    set(C4_DIRECT 1)
    set(C4_FASTPATH 0)
    if(C4_VARIANT_ID GREATER_EQUAL 2)
        set(C4_FASTPATH 1)
    endif()
endif()

if(NOT EXISTS "${LVGL_SOURCE_DIR}/lv_version.h")
    message(FATAL_ERROR "LVGL 9.3 source not found at ${LVGL_SOURCE_DIR}")
endif()
if(NOT EXISTS "${DSP_SOURCE_DIR}/acquisition.cpp")
    message(FATAL_ERROR "DSP sources not found at ${DSP_SOURCE_DIR}")
endif()

file(GLOB_RECURSE C4_LVGL_SOURCES CONFIGURE_DEPENDS "${LVGL_SOURCE_DIR}/src/*.c")
add_library(c4_lvgl STATIC ${C4_LVGL_SOURCES})
target_include_directories(c4_lvgl SYSTEM PUBLIC "${LVGL_SOURCE_DIR}" "${LVGL_SOURCE_DIR}/src")
target_include_directories(c4_lvgl PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_include_directories(c4_lvgl BEFORE PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_compile_definitions(c4_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE LV_KCONFIG_IGNORE)

file(GLOB C4_SIMULATOR_SOURCES CONFIGURE_DEPENDS
    "${FREESCOPE_ROOT}/simulator/src/core_*.cpp"
    "${FREESCOPE_ROOT}/simulator/src/scope_dialog.cpp"
    "${FREESCOPE_ROOT}/simulator/src/scope_format.cpp"
    "${FREESCOPE_ROOT}/simulator/src/scope_model*.cpp"
    "${FREESCOPE_ROOT}/simulator/src/scope_view.cpp"
    "${FREESCOPE_ROOT}/simulator/src/ui_*.cpp"
    "${FREESCOPE_ROOT}/simulator/src/view_*.cpp"
    "${FREESCOPE_ROOT}/simulator/src/waveform_*.cpp")
file(GLOB C4_DSP_SOURCES CONFIGURE_DEPENDS "${DSP_SOURCE_DIR}/*.cpp")
if(C4_BUILD_ARM)
    set_property(SOURCE ${C4_DSP_SOURCES} APPEND PROPERTY
        COMPILE_OPTIONS -mno-unaligned-access -fno-store-merging)
endif()

set(C4_COMMON_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/capture_pipeline.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/deep_memory.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/c4_benchmark.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/c4_main.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/c4_port.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/rgb565_waveform.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/generated_barlow_fonts.c"
    ${C4_SIMULATOR_SOURCES}
    ${C4_DSP_SOURCES})

function(configure_c4_app target_name host_build)
    target_include_directories(${target_name} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/../bsp"
        "${CMAKE_CURRENT_LIST_DIR}/../freertos_port"
        "${FREESCOPE_ROOT}/simulator/src"
        "${DSP_SOURCE_DIR}"
        "${FREERTOS_SOURCE_DIR}/include"
        "${FREERTOS_SOURCE_DIR}/portable/GCC/ARM_CA9"
        "${XILINX_STANDALONE_SOURCE_DIR}/common"
        "${XILINX_STANDALONE_SOURCE_DIR}/arm/cortexa9"
        "${C4_GENERATED_DIR}")
    target_compile_definitions(${target_name} PRIVATE
        LV_CONF_INCLUDE_SIMPLE LV_KCONFIG_IGNORE FREESCOPE_STATIC_BARLOW_FONT)
    target_include_directories(${target_name} BEFORE PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    if(host_build)
        target_compile_definitions(${target_name} PRIVATE FREESCOPE_HOST=1)
        if(MSVC)
            target_compile_options(${target_name} PRIVATE /W4 /permissive-)
        else()
            target_compile_options(${target_name} PRIVATE -O2 -Wall -Wextra -Wshadow -ffp-contract=off)
        endif()
    endif()
    target_link_libraries(${target_name} PRIVATE c4_lvgl)
endfunction()

set(C4_VARIANT_DEFINITIONS
    FREESCOPE_C4_VARIANT_ID=${C4_VARIANT_ID}
    FREESCOPE_C4_DIRECT=${C4_DIRECT}
    FREESCOPE_C4_FASTPATH=${C4_FASTPATH})
set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_main.cpp" APPEND PROPERTY
    COMPILE_DEFINITIONS ${C4_VARIANT_DEFINITIONS})
set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_benchmark.cpp" APPEND PROPERTY
    COMPILE_DEFINITIONS ${C4_VARIANT_DEFINITIONS})
if(C4_VARIANT_ID EQUAL 1)
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_benchmark.cpp" APPEND PROPERTY
        COMPILE_DEFINITIONS FREESCOPE_C4_FULL_DIAGRAM_REDRAW)
endif()
if(C4_VARIANT_ID EQUAL 3)
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_main.cpp" APPEND PROPERTY
        COMPILE_DEFINITIONS FREESCOPE_C4_SINGLE_ADC)
endif()
if(C4_VARIANT_ID EQUAL 4)
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_benchmark.cpp" APPEND PROPERTY
        COMPILE_DEFINITIONS FREESCOPE_C4_LIVE_ADC)
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/c4_freertos.cpp" APPEND PROPERTY
        COMPILE_DEFINITIONS FREESCOPE_C4_LIVE_ADC)
endif()

add_executable(host_c4_ref ${C4_COMMON_SOURCES})
configure_c4_app(host_c4_ref TRUE)

if(C4_BUILD_ARM)
    if(NOT EXISTS "${FREERTOS_SOURCE_DIR}/tasks.c")
        message(FATAL_ERROR "FreeRTOS 10.x source not found at ${FREERTOS_SOURCE_DIR}")
    endif()
    if(NOT EXISTS "${C4_GENERATED_DIR}/expected_crc_c4.h")
        message(FATAL_ERROR "Expected host CRC header missing from ${C4_GENERATED_DIR}")
    endif()

    set(C4_ARM_OPTIONS -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3 -ffreestanding
        -fno-builtin -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections
        -Wall -Wextra -Wshadow -mno-unaligned-access -fno-store-merging -ffp-contract=off)
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/capture_pipeline.cpp" APPEND PROPERTY
        COMPILE_OPTIONS -mno-unaligned-access -fno-store-merging)
    target_compile_options(c4_lvgl PRIVATE ${C4_ARM_OPTIONS} -w)
    add_executable(c4_firmware.elf
        ${C4_COMMON_SOURCES}
        "${CMAKE_CURRENT_LIST_DIR}/c4_freertos.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/startup_c4.S"
        "${FREESCOPE_ROOT}/zynq/bsp/cache.c"
        "${FREESCOPE_ROOT}/zynq/bsp/memory.c"
        "${FREESCOPE_ROOT}/zynq/bsp/mmu.c"
        "${FREESCOPE_ROOT}/zynq/bsp/ps7_init.c"
        "${FREESCOPE_ROOT}/zynq/bsp/timer.c"
        "${FREESCOPE_ROOT}/zynq/freertos_port/port.c"
        "${FREESCOPE_ROOT}/zynq/freertos_port/vectors.S"
        "${FREERTOS_SOURCE_DIR}/tasks.c"
        "${FREERTOS_SOURCE_DIR}/list.c"
        "${FREERTOS_SOURCE_DIR}/queue.c"
        "${FREERTOS_SOURCE_DIR}/portable/MemMang/heap_4.c"
        "${FREERTOS_SOURCE_DIR}/portable/GCC/ARM_CA9/portASM.S")
    configure_c4_app(c4_firmware.elf FALSE)
    target_compile_options(c4_firmware.elf PRIVATE ${C4_ARM_OPTIONS})
    target_compile_definitions(c4_firmware.elf PRIVATE FREESCOPE_CACHE_MODE=2)
    target_compile_options(c4_firmware.elf PRIVATE $<$<COMPILE_LANGUAGE:C>:-w>)
    target_link_options(c4_firmware.elf PRIVATE
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -nostdlib -nostartfiles -nodefaultlibs
        "-T${CMAKE_CURRENT_LIST_DIR}/c4_linker.ld"
        -Wl,--gc-sections -Wl,-Map=c4_firmware.map)
    target_link_libraries(c4_firmware.elf PRIVATE
        -Wl,--start-group stdc++ c m gcc nosys -Wl,--end-group)
    set_property(TARGET c4_firmware.elf APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/c4_linker.ld")
    add_custom_command(TARGET c4_firmware.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:c4_firmware.elf>
                ${CMAKE_CURRENT_BINARY_DIR}/c4_firmware.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:c4_firmware.elf>)

    add_executable(ps_init.elf
        "${FREESCOPE_ROOT}/zynq/bsp/memory.c"
        "${FREESCOPE_ROOT}/zynq/bsp/ps7_init.c"
        "${FREESCOPE_ROOT}/zynq/bsp/ps_init_main.c"
        "${FREESCOPE_ROOT}/zynq/bsp/startup.S"
        "${FREESCOPE_ROOT}/zynq/bsp/vectors.S")
    target_include_directories(ps_init.elf PRIVATE "${FREESCOPE_ROOT}/zynq/bsp")
    target_compile_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -O2 -ffreestanding -fno-builtin -Wall -Wextra)
    target_link_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs
        "-T${FREESCOPE_ROOT}/zynq/bsp/ps_init_linker.ld"
        -Wl,--gc-sections -Wl,-Map=ps_init.map)
    target_link_libraries(ps_init.elf PRIVATE gcc)
    add_custom_command(TARGET ps_init.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:ps_init.elf>
                ${CMAKE_CURRENT_BINARY_DIR}/ps_init.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:ps_init.elf>)
endif()
