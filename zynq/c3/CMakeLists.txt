cmake_minimum_required(VERSION 3.20)
project(FreescopeC3Lvgl C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(FREESCOPE_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(LVGL_SOURCE_DIR "${FREESCOPE_ROOT}/../simulator/build-pc2/_deps/lvgl-src" CACHE PATH
    "Read-only LVGL 9.3 source tree")
set(FREERTOS_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/ThirdParty/bsp/freertos10_xilinx_v1_12/src/Source" CACHE PATH
    "Read-only Xilinx FreeRTOS 10.x source tree")
set(XILINX_STANDALONE_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/lib/bsp/standalone_v8_0/src" CACHE PATH
    "Read-only Vitis standalone BSP headers used by the Cortex-A9 port")
set(C3_PIXEL_FORMAT "XRGB8888" CACHE STRING "C3 framebuffer format")
set_property(CACHE C3_PIXEL_FORMAT PROPERTY STRINGS XRGB8888 RGB565)
set(C3_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated" CACHE PATH
    "Generated host CRC header directory")
option(C3_BUILD_ARM "Build the Cortex-A9 C3 ELFs" ON)

if(C3_PIXEL_FORMAT STREQUAL "RGB565")
    set(C3_RGB565 1)
elseif(C3_PIXEL_FORMAT STREQUAL "XRGB8888")
    set(C3_RGB565 0)
else()
    message(FATAL_ERROR "C3_PIXEL_FORMAT must be XRGB8888 or RGB565")
endif()

if(NOT EXISTS "${LVGL_SOURCE_DIR}/lv_version.h")
    message(FATAL_ERROR "LVGL 9.3 source not found at ${LVGL_SOURCE_DIR}")
endif()

file(GLOB_RECURSE LVGL_C_SOURCES CONFIGURE_DEPENDS "${LVGL_SOURCE_DIR}/src/*.c")
add_library(c3_lvgl STATIC ${LVGL_C_SOURCES})
target_include_directories(c3_lvgl SYSTEM PUBLIC "${LVGL_SOURCE_DIR}" "${LVGL_SOURCE_DIR}/src")
target_include_directories(c3_lvgl PUBLIC "${FREESCOPE_ROOT}/lvgl_port")
target_compile_definitions(c3_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE LV_KCONFIG_IGNORE)

set(C3_COMMON_SOURCES
    "${FREESCOPE_ROOT}/app/lvgl_scope_scene.c"
    "${FREESCOPE_ROOT}/lvgl_port/lvgl_port.c"
    "${CMAKE_CURRENT_LIST_DIR}/c3_benchmark.c"
)

add_executable(host_lvgl_ref "${FREESCOPE_ROOT}/host_lvgl_ref/main.c" ${C3_COMMON_SOURCES})
target_sources(host_lvgl_ref PRIVATE "${CMAKE_CURRENT_LIST_DIR}/host_platform.c")
target_include_directories(host_lvgl_ref PRIVATE
    "${FREESCOPE_ROOT}/app" "${FREESCOPE_ROOT}/bsp" "${FREESCOPE_ROOT}/lvgl_port"
    "${CMAKE_CURRENT_LIST_DIR}"
    "${C3_GENERATED_DIR}")
target_compile_definitions(host_lvgl_ref PRIVATE
    FREESCOPE_HOST=1 FREESCOPE_C3_DETERMINISTIC_TICK=1 FREESCOPE_DEFAULT_RGB565=${C3_RGB565}
    FREESCOPE_LVGL_DRAW_BUF_LINES=64)
target_link_libraries(host_lvgl_ref PRIVATE c3_lvgl)
if(MSVC)
    target_compile_options(host_lvgl_ref PRIVATE /W4)
else()
    target_compile_options(host_lvgl_ref PRIVATE -O2 -Wall -Wextra -Wshadow)
    target_compile_options(c3_lvgl PRIVATE -O2 -Wall -Wextra)
endif()

if(C3_BUILD_ARM)
    if(NOT EXISTS "${FREERTOS_SOURCE_DIR}/tasks.c")
        message(FATAL_ERROR "FreeRTOS 10.x source not found at ${FREERTOS_SOURCE_DIR}")
    endif()
    set(C3_ARM_OPTIONS -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3 -ffreestanding
        -fno-builtin -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow)
    target_compile_options(c3_lvgl PRIVATE ${C3_ARM_OPTIONS})

    set(C3_BSP_SOURCES
        "${FREESCOPE_ROOT}/bsp/cache.c"
        "${FREESCOPE_ROOT}/bsp/memory.c"
        "${FREESCOPE_ROOT}/bsp/mmu.c"
        "${FREESCOPE_ROOT}/bsp/ps7_init.c"
        "${FREESCOPE_ROOT}/bsp/timer.c")

    function(configure_c3_arm_target target_name execution_model acq_load)
        add_executable(${target_name}
            "${CMAKE_CURRENT_LIST_DIR}/c3_main.c"
            ${C3_COMMON_SOURCES}
            ${C3_BSP_SOURCES}
            "${FREESCOPE_ROOT}/bsp/startup_c3.S")
        target_include_directories(${target_name} PRIVATE
            "${FREESCOPE_ROOT}/app" "${FREESCOPE_ROOT}/bsp" "${FREESCOPE_ROOT}/lvgl_port"
            "${FREESCOPE_ROOT}/freertos_port" "${CMAKE_CURRENT_LIST_DIR}" "${C3_GENERATED_DIR}"
            "${FREERTOS_SOURCE_DIR}/include"
            "${FREERTOS_SOURCE_DIR}/portable/GCC/ARM_CA9"
            "${XILINX_STANDALONE_SOURCE_DIR}/common"
            "${XILINX_STANDALONE_SOURCE_DIR}/arm/cortexa9")
        target_compile_definitions(${target_name} PRIVATE
            FREESCOPE_C3_DETERMINISTIC_TICK=1 FREESCOPE_DEFAULT_RGB565=${C3_RGB565}
            FREESCOPE_LVGL_DRAW_BUF_LINES=64 FREESCOPE_VERIFY_DDR=1
            C3_EXECUTION_MODEL_${execution_model}=1
            C3_ACQ_LOAD=${acq_load} FREESCOPE_CACHE_MODE=2)
        target_compile_options(${target_name} PRIVATE ${C3_ARM_OPTIONS})
        target_link_options(${target_name} PRIVATE
            -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -nostdlib -nostartfiles -nodefaultlibs
            "-T${FREESCOPE_ROOT}/bsp/c3_linker.ld"
            -Wl,--gc-sections -Wl,-Map=${target_name}.map)
        target_link_libraries(${target_name} PRIVATE c3_lvgl gcc)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target_name}> ${CMAKE_CURRENT_BINARY_DIR}/${target_name}.bin
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target_name}>)
    endfunction()

    set(FREERTOS_CORE_SOURCES
        "${FREERTOS_SOURCE_DIR}/tasks.c"
        "${FREERTOS_SOURCE_DIR}/list.c"
        "${FREERTOS_SOURCE_DIR}/queue.c"
        "${FREERTOS_SOURCE_DIR}/portable/MemMang/heap_4.c"
        "${FREESCOPE_ROOT}/freertos_port/port.c"
        "${FREERTOS_SOURCE_DIR}/portable/GCC/ARM_CA9/portASM.S")

    foreach(target_name IN ITEMS c3_baremetal.elf c3_rtos_single.elf c3_rtos_acq.elf)
        if(target_name STREQUAL "c3_baremetal.elf")
            set(execution_model BAREMETAL)
            set(acq_load 0)
            set(extra_sources "${FREESCOPE_ROOT}/bsp/vectors.S")
        elseif(target_name STREQUAL "c3_rtos_single.elf")
            set(execution_model FREERTOS)
            set(acq_load 0)
            set(extra_sources ${FREERTOS_CORE_SOURCES})
        else()
            set(execution_model FREERTOS)
            set(acq_load 1)
            set(extra_sources ${FREERTOS_CORE_SOURCES})
        endif()
        configure_c3_arm_target(${target_name} ${execution_model} ${acq_load})
        if(execution_model STREQUAL "FREERTOS")
            target_sources(${target_name} PRIVATE
                "${FREESCOPE_ROOT}/freertos_port/rtos_port.c"
                "${FREESCOPE_ROOT}/freertos_port/vectors.S"
                ${extra_sources})
        else()
            target_sources(${target_name} PRIVATE ${extra_sources})
        endif()
    endforeach()

    add_executable(ps_init.elf
        "${FREESCOPE_ROOT}/bsp/memory.c"
        "${FREESCOPE_ROOT}/bsp/ps7_init.c"
        "${FREESCOPE_ROOT}/bsp/ps_init_main.c"
        "${FREESCOPE_ROOT}/bsp/startup.S"
        "${FREESCOPE_ROOT}/bsp/vectors.S")
    target_include_directories(ps_init.elf PRIVATE "${FREESCOPE_ROOT}/bsp")
    target_compile_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -O2 -ffreestanding -fno-builtin -Wall -Wextra)
    target_link_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs "-T${FREESCOPE_ROOT}/bsp/ps_init_linker.ld"
        -Wl,--gc-sections -Wl,-Map=ps_init.map)
    target_link_libraries(ps_init.elf PRIVATE gcc)
    add_custom_command(TARGET ps_init.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:ps_init.elf> ${CMAKE_CURRENT_BINARY_DIR}/ps_init.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:ps_init.elf>)
endif()
