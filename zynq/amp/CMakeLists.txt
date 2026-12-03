cmake_minimum_required(VERSION 3.20)
project(FreescopeAmp LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(FREESCOPE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(FREESCOPE_LWIP_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/ThirdParty/sw_services/lwip211_v1_8/src/lwip-2.1.1" CACHE PATH "Read-only lwIP 2.1.1 sources")
set(FREESCOPE_LVGL_SOURCE_DIR "${FREESCOPE_ROOT}/simulator/build-pc2/_deps/lvgl-src" CACHE PATH "Read-only LVGL 9.3 sources")
set(FREERTOS_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/ThirdParty/bsp/freertos10_xilinx_v1_12/src/Source" CACHE PATH "Read-only FreeRTOS sources")
set(XILINX_STANDALONE_SOURCE_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/lib/bsp/standalone_v8_0/src" CACHE PATH "Read-only standalone BSP headers")
option(AMP_BUILD_ARM "Build both Zynq AMP firmware images" OFF)

add_executable(amp_ipc_tests
    tests/amp_ipc_tests.c amp_ipc.c
    "${FREESCOPE_ROOT}/zynq/net/scope_proto.c"
    "${FREESCOPE_ROOT}/zynq/net/ws_proto.c")
target_include_directories(amp_ipc_tests PRIVATE . "${FREESCOPE_ROOT}/zynq/net")
if(MSVC)
    target_compile_options(amp_ipc_tests PRIVATE /W4 /WX)
else()
    target_compile_options(amp_ipc_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Werror)
endif()

file(GLOB AMP_PROTOCOL_SOURCES CONFIGURE_DEPENDS "${FREESCOPE_ROOT}/dsp/src/protocol_*.cpp")

file(GLOB AMP_SCOPE_MODEL_SOURCES CONFIGURE_DEPENDS
    "${FREESCOPE_ROOT}/simulator/src/scope_model*.cpp")
set(AMP_HOST_CORE
    ${AMP_SCOPE_MODEL_SOURCES}
    "${FREESCOPE_ROOT}/simulator/src/scope_dialog.cpp"
    "${FREESCOPE_ROOT}/simulator/src/scope_format.cpp"
    "${FREESCOPE_ROOT}/simulator/src/ui_i18n.cpp"
    "${FREESCOPE_ROOT}/simulator/src/core_fft.cpp"
    "${FREESCOPE_ROOT}/simulator/src/core_storage.cpp"
    "${FREESCOPE_ROOT}/simulator/src/core_bus.cpp"
    ${AMP_PROTOCOL_SOURCES})
target_sources(amp_ipc_tests PRIVATE
    tests/amp_bus_tests.cpp tests/amp_link_tests.cpp
    cpu0/bus_scpi.cpp cpu0/stm32_link_bridge.cpp cpu0/ui_json.cpp
    "${FREESCOPE_ROOT}/link/src/link_proto.c"
    "${FREESCOPE_ROOT}/link/zynq/link_zynq_client.c"
    "${FREESCOPE_ROOT}/link/sim/link_transports.c"
    "${FREESCOPE_ROOT}/stm32/src/stm32_core.c"
    ${AMP_HOST_CORE})
target_include_directories(amp_ipc_tests PRIVATE cpu0
    "${FREESCOPE_ROOT}/simulator/src" "${FREESCOPE_ROOT}/dsp/src"
    "${FREESCOPE_ROOT}/link/src" "${FREESCOPE_ROOT}/link/zynq"
    "${FREESCOPE_ROOT}/link/sim" "${FREESCOPE_ROOT}/stm32/src")

add_executable(deep_memory_tests
    tests/deep_memory_tests.cpp
    "${FREESCOPE_ROOT}/zynq/c4/deep_memory.cpp" ${AMP_HOST_CORE})
target_include_directories(deep_memory_tests PRIVATE
    "${FREESCOPE_ROOT}/zynq/c4" "${FREESCOPE_ROOT}/simulator/src" "${FREESCOPE_ROOT}/dsp/src")
if(MSVC)
    target_compile_options(deep_memory_tests PRIVATE /W4 /WX)
else()
    target_compile_options(deep_memory_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(AMP_BUILD_ARM)
    if(NOT EXISTS "${FREESCOPE_LVGL_SOURCE_DIR}/lv_version.h")
        message(FATAL_ERROR "LVGL 9.3 source not found at ${FREESCOPE_LVGL_SOURCE_DIR}")
    endif()
    if(NOT EXISTS "${FREERTOS_SOURCE_DIR}/tasks.c")
        message(FATAL_ERROR "FreeRTOS source not found at ${FREERTOS_SOURCE_DIR}")
    endif()
    if(NOT EXISTS "${FREESCOPE_LWIP_DIR}/src/core/init.c")
        message(FATAL_ERROR "lwIP 2.1.1 source not found at ${FREESCOPE_LWIP_DIR}")
    endif()
    file(GLOB_RECURSE AMP_LVGL_SOURCES CONFIGURE_DEPENDS "${FREESCOPE_LVGL_SOURCE_DIR}/src/*.c")
    add_library(amp_lvgl STATIC ${AMP_LVGL_SOURCES})
    target_include_directories(amp_lvgl SYSTEM PUBLIC "${FREESCOPE_LVGL_SOURCE_DIR}" "${FREESCOPE_LVGL_SOURCE_DIR}/src")
    target_include_directories(amp_lvgl BEFORE PUBLIC "${FREESCOPE_ROOT}/zynq/c4")
    target_compile_definitions(amp_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE LV_KCONFIG_IGNORE)
    target_compile_options(amp_lvgl PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3 -ffreestanding -fno-builtin -w)

    file(GLOB AMP_SIMULATOR_SOURCES CONFIGURE_DEPENDS
        "${FREESCOPE_ROOT}/simulator/src/core_*.cpp"
        "${FREESCOPE_ROOT}/simulator/src/scope_dialog.cpp"
        "${FREESCOPE_ROOT}/simulator/src/scope_format.cpp"
        "${FREESCOPE_ROOT}/simulator/src/scope_model*.cpp"
        "${FREESCOPE_ROOT}/simulator/src/scope_view.cpp"
        "${FREESCOPE_ROOT}/simulator/src/ui_*.cpp"
        "${FREESCOPE_ROOT}/simulator/src/view_*.cpp"
        "${FREESCOPE_ROOT}/simulator/src/waveform_*.cpp")
    set(AMP_SCOPE_DIALOG_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/scope_dialog.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${FREESCOPE_ROOT}/simulator/src/scope_dialog.cpp")
    file(READ "${FREESCOPE_ROOT}/simulator/src/scope_dialog.cpp" AMP_SCOPE_DIALOG_CONTENT)
    string(REPLACE "Text32 itemTitle = traceLabel(result.source);"
        "Text32 itemTitle(traceLabel(result.source).view());"
        AMP_SCOPE_DIALOG_CONTENT "${AMP_SCOPE_DIALOG_CONTENT}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
    file(WRITE "${AMP_SCOPE_DIALOG_SOURCE}" "${AMP_SCOPE_DIALOG_CONTENT}")
    list(FILTER AMP_SIMULATOR_SOURCES EXCLUDE REGEX "/scope_dialog\\.cpp$")
    list(APPEND AMP_SIMULATOR_SOURCES "${AMP_SCOPE_DIALOG_SOURCE}")
    file(GLOB AMP_DSP_SOURCES CONFIGURE_DEPENDS "${FREESCOPE_ROOT}/dsp/src/*.cpp")

    set(AMP_CPU0_SOURCES
        cpu0/amp_cpu0_main.cpp cpu0/amp_capture.cpp cpu0/amp_scpi.cpp cpu0/amp_publish.cpp
        cpu0/ui_json.cpp cpu0/bus_scpi.cpp cpu0/stm32_link_bridge.cpp amp_ipc.c
        "${FREESCOPE_ROOT}/link/src/link_proto.c"
        "${FREESCOPE_ROOT}/link/zynq/link_zynq_client.c"
        "${FREESCOPE_ROOT}/zynq/c4/capture_pipeline.cpp"
        "${FREESCOPE_ROOT}/zynq/c4/deep_memory.cpp"
        "${FREESCOPE_ROOT}/zynq/c4/c4_port.cpp"
        "${FREESCOPE_ROOT}/zynq/c4/rgb565_waveform.cpp"
        "${FREESCOPE_ROOT}/zynq/c4/generated_barlow_fonts.c"
        ${AMP_SIMULATOR_SOURCES} ${AMP_DSP_SOURCES}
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
    add_executable(amp_cpu0_ui.elf ${AMP_CPU0_SOURCES} cpu0/startup_cpu0.S)
    set(AMP_CPU0_FLAGS -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3 -ffreestanding -fno-builtin
        -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow
        -mno-unaligned-access -fno-store-merging -ffp-contract=off)
    target_include_directories(amp_cpu0_ui.elf BEFORE PRIVATE "${FREESCOPE_ROOT}/zynq/c4")
    target_include_directories(amp_cpu0_ui.elf PRIVATE . "${FREESCOPE_ROOT}/zynq/bsp"
        "${FREESCOPE_ROOT}/zynq/freertos_port" "${FREESCOPE_ROOT}/simulator/src"
        "${FREESCOPE_ROOT}/dsp/src" "${FREESCOPE_ROOT}/link/src" "${FREESCOPE_ROOT}/link/zynq"
        "${FREERTOS_SOURCE_DIR}/include"
        "${FREERTOS_SOURCE_DIR}/portable/GCC/ARM_CA9" "${XILINX_STANDALONE_SOURCE_DIR}/common"
        "${XILINX_STANDALONE_SOURCE_DIR}/arm/cortexa9")
    target_compile_definitions(amp_cpu0_ui.elf PRIVATE FREESCOPE_CACHE_MODE=2 FREESCOPE_AMP_IPC_SECTION=0x0F0u
        FREESCOPE_STATIC_BARLOW_FONT FREESCOPE_C4_DIRECT=1 FREESCOPE_C4_FASTPATH=1
        LV_CONF_INCLUDE_SIMPLE LV_KCONFIG_IGNORE)
    target_compile_options(amp_cpu0_ui.elf PRIVATE ${AMP_CPU0_FLAGS}
        $<$<COMPILE_LANGUAGE:C>:-w>)
    target_link_options(amp_cpu0_ui.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs "-T${CMAKE_CURRENT_LIST_DIR}/cpu0/cpu0_linker.ld"
        -Wl,--gc-sections -Wl,--build-id=none -Wl,-Map=amp_cpu0_ui.map)
    target_link_libraries(amp_cpu0_ui.elf PRIVATE amp_lvgl -Wl,--start-group stdc++ c m gcc nosys -Wl,--end-group)
    add_custom_command(TARGET amp_cpu0_ui.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:amp_cpu0_ui.elf> ${CMAKE_CURRENT_BINARY_DIR}/amp_cpu0_ui.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:amp_cpu0_ui.elf>)

    set(LWIP_ROOT "${FREESCOPE_LWIP_DIR}")
    set(LWIP_SOURCES
        "${LWIP_ROOT}/src/core/def.c" "${LWIP_ROOT}/src/core/inet_chksum.c"
        "${LWIP_ROOT}/src/core/init.c" "${LWIP_ROOT}/src/core/ip.c"
        "${LWIP_ROOT}/src/core/mem.c" "${LWIP_ROOT}/src/core/memp.c"
        "${LWIP_ROOT}/src/core/netif.c" "${LWIP_ROOT}/src/core/pbuf.c"
        "${LWIP_ROOT}/src/core/stats.c" "${LWIP_ROOT}/src/core/sys.c"
        "${LWIP_ROOT}/src/core/tcp.c" "${LWIP_ROOT}/src/core/tcp_in.c"
        "${LWIP_ROOT}/src/core/tcp_out.c" "${LWIP_ROOT}/src/core/timeouts.c"
        "${LWIP_ROOT}/src/core/udp.c" "${LWIP_ROOT}/src/core/ipv4/etharp.c"
        "${LWIP_ROOT}/src/core/ipv4/icmp.c" "${LWIP_ROOT}/src/core/ipv4/ip4.c"
        "${LWIP_ROOT}/src/core/ipv4/ip4_addr.c" "${LWIP_ROOT}/src/core/ipv4/ip4_frag.c"
        "${LWIP_ROOT}/src/netif/ethernet.c")
    add_library(amp_lwip STATIC ${LWIP_SOURCES})
    target_include_directories(amp_lwip PUBLIC "${FREESCOPE_ROOT}/zynq/net/lwip_port"
        "${LWIP_ROOT}/src/include" "${FREESCOPE_ROOT}/zynq/bsp")
    target_compile_definitions(amp_lwip PUBLIC IP_REASSEMBLY=0 IP_FRAG=0)
    target_compile_options(amp_lwip PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3
        -ffreestanding -fno-builtin -Wno-unused-parameter -Wno-address)

    if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/generated/web_assets.c")
        message(FATAL_ERROR "Generate AMP web assets before configuring the ARM build")
    endif()
    add_executable(amp_cpu1_net.elf
        cpu1/cpu1_main.c cpu1/cpu1_gic.c cpu1/cpu1_mmu.c cpu1/cpu1_cache.c
        cpu1/startup_cpu1.S cpu1/vectors_cpu1.S amp_ipc.c
        "${FREESCOPE_ROOT}/zynq/net/gem0_driver.c"
        "${FREESCOPE_ROOT}/zynq/net/scope_proto.c"
        "${FREESCOPE_ROOT}/zynq/net/ws_proto.c"
        "${FREESCOPE_ROOT}/zynq/net/fs_scpi.c"
        "${FREESCOPE_ROOT}/zynq/net/fs_ram_backend.c"
        "${FREESCOPE_ROOT}/zynq/net/web_server.c"
        "${FREESCOPE_ROOT}/zynq/net/scope_server.c"
        "${FREESCOPE_ROOT}/zynq/net/lwip_port/sys_arch_baremetal.c"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/web_assets.c"
        "${FREESCOPE_ROOT}/zynq/bsp/memory.c"
        "${FREESCOPE_ROOT}/zynq/bsp/timer.c")
    target_include_directories(amp_cpu1_net.elf PRIVATE . "${FREESCOPE_ROOT}/zynq/net"
        "${FREESCOPE_ROOT}/zynq/net/lwip_port" "${FREESCOPE_ROOT}/zynq/bsp"
        "${FREESCOPE_ROOT}/storage/src")
    target_compile_options(amp_cpu1_net.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -O3 -ffreestanding -fno-builtin -fno-exceptions -Wall -Wextra -Wshadow -Werror)
    target_compile_definitions(amp_cpu1_net.elf PRIVATE FREESCOPE_AMP_BUILD=1)
    target_link_options(amp_cpu1_net.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs "-T${CMAKE_CURRENT_LIST_DIR}/cpu1/cpu1_linker.ld"
        -Wl,--gc-sections -Wl,--build-id=none -Wl,-Map=amp_cpu1_net.map)
    target_link_libraries(amp_cpu1_net.elf PRIVATE amp_lwip gcc)
    add_custom_command(TARGET amp_cpu1_net.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:amp_cpu1_net.elf> ${CMAKE_CURRENT_BINARY_DIR}/amp_cpu1_net.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:amp_cpu1_net.elf>)

    add_executable(ps_init.elf
        "${FREESCOPE_ROOT}/zynq/bsp/memory.c" "${FREESCOPE_ROOT}/zynq/bsp/ps7_init.c"
        "${FREESCOPE_ROOT}/zynq/bsp/ps_init_main.c" "${FREESCOPE_ROOT}/zynq/bsp/startup.S"
        "${FREESCOPE_ROOT}/zynq/bsp/vectors.S")
    target_include_directories(ps_init.elf PRIVATE "${FREESCOPE_ROOT}/zynq/bsp")
    target_compile_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -O2 -ffreestanding -fno-builtin -Wall -Wextra -Wno-sign-compare)
    target_link_options(ps_init.elf PRIVATE -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs "-T${FREESCOPE_ROOT}/zynq/bsp/ps_init_linker.ld"
        -Wl,--gc-sections -Wl,--build-id=none -Wl,-Map=ps_init.map)
    target_link_libraries(ps_init.elf PRIVATE gcc)
    add_custom_command(TARGET ps_init.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:ps_init.elf> ${CMAKE_CURRENT_BINARY_DIR}/ps_init.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:ps_init.elf>)
endif()
