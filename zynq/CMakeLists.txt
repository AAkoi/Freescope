cmake_minimum_required(VERSION 3.20)
project(FreescopeZynqBenchmark C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(FREESCOPE_OPTIMIZATION "O2" CACHE STRING "ARM optimisation level")
set_property(CACHE FREESCOPE_OPTIMIZATION PROPERTY STRINGS O2 O3 Os)
set(FREESCOPE_CACHE_MODE "Legacy" CACHE STRING "Memory and cache mode")
set_property(CACHE FREESCOPE_CACHE_MODE PROPERTY STRINGS Legacy MMU-L1 MMU-L1-L2)
option(FREESCOPE_DIRTY_FLUSH "Clean only tracked dirty rectangles" OFF)
option(FREESCOPE_USE_NEON "Use NEON scene kernels" OFF)
option(FREESCOPE_VERIFY_DDR "Invalidate caches before checking framebuffer CRCs" OFF)
option(BUILD_ARM "Build the Cortex-A9 ELF images" ON)

if(FREESCOPE_CACHE_MODE STREQUAL "Legacy")
    set(FREESCOPE_CACHE_MODE_VALUE 0)
elseif(FREESCOPE_CACHE_MODE STREQUAL "MMU-L1")
    set(FREESCOPE_CACHE_MODE_VALUE 1)
elseif(FREESCOPE_CACHE_MODE STREQUAL "MMU-L1-L2")
    set(FREESCOPE_CACHE_MODE_VALUE 2)
else()
    message(FATAL_ERROR "FREESCOPE_CACHE_MODE must be Legacy, MMU-L1, or MMU-L1-L2")
endif()

set(FREESCOPE_APP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/app")
set(FREESCOPE_BSP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bsp")
set(FREESCOPE_NET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/net")
set(FREESCOPE_LWIP_DIR "G:/dowmload/Vivado20222/Vitis/2022.2/data/embeddedsw/ThirdParty/sw_services/lwip211_v1_8/src/lwip-2.1.1" CACHE PATH
    "Read-only Vitis 2022.2 lwIP 2.1.1 core source tree")
set(FREESCOPE_LVGL_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../simulator/build-pc2/_deps/lvgl-src" CACHE PATH
    "Read-only LVGL 9.3 source used by the optional lvgl_port")
if(EXISTS "${FREESCOPE_LVGL_SOURCE_DIR}/lv_version.h")
    message(STATUS "Using read-only LVGL source at ${FREESCOPE_LVGL_SOURCE_DIR}")
else()
    message(WARNING "LVGL 9.3 source was not found at ${FREESCOPE_LVGL_SOURCE_DIR}")
endif()

if(BUILD_ARM)
    add_executable(benchmark.elf
        app/main.c
        app/scene_engine.c
        bsp/cache.c
        bsp/memory.c
        bsp/mmu.c
        bsp/ps7_init.c
        bsp/result_writer.c
        bsp/startup.S
        bsp/timer.c
        bsp/vectors.S
        lvgl_port/lvgl_port.c
    )
    target_include_directories(benchmark.elf PRIVATE "${FREESCOPE_APP_DIR}" "${FREESCOPE_BSP_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/lvgl_port")
    target_compile_definitions(benchmark.elf PRIVATE
        FREESCOPE_CACHE_MODE=${FREESCOPE_CACHE_MODE_VALUE}
        FREESCOPE_DIRTY_FLUSH=$<BOOL:${FREESCOPE_DIRTY_FLUSH}>
        FREESCOPE_USE_NEON=$<BOOL:${FREESCOPE_USE_NEON}>
        FREESCOPE_VERIFY_DDR=$<BOOL:${FREESCOPE_VERIFY_DDR}>
    )
    target_compile_options(benchmark.elf PRIVATE
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -${FREESCOPE_OPTIMIZATION} -ffreestanding -fno-builtin
        -fno-exceptions -fno-rtti -Wall -Wextra -Wshadow
    )
    target_link_options(benchmark.elf PRIVATE
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs
        "-T${CMAKE_CURRENT_SOURCE_DIR}/bsp/linker.ld"
        -Wl,--gc-sections -Wl,-Map=benchmark.map
    )
    target_link_libraries(benchmark.elf PRIVATE gcc)
    add_custom_command(TARGET benchmark.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:benchmark.elf> ${CMAKE_CURRENT_BINARY_DIR}/benchmark.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:benchmark.elf>
    )

    add_executable(ps_init.elf
        bsp/memory.c
        bsp/ps7_init.c
        bsp/ps_init_main.c
        bsp/startup.S
        bsp/vectors.S
    )
    target_include_directories(ps_init.elf PRIVATE "${FREESCOPE_BSP_DIR}")
    target_compile_options(ps_init.elf PRIVATE
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -O2 -ffreestanding -fno-builtin
        -fno-exceptions -fno-rtti -Wall -Wextra
    )
    target_link_options(ps_init.elf PRIVATE
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -nostdlib -nostartfiles -nodefaultlibs
        "-T${CMAKE_CURRENT_SOURCE_DIR}/bsp/ps_init_linker.ld"
        -Wl,--gc-sections -Wl,-Map=ps_init.map
    )
    target_link_libraries(ps_init.elf PRIVATE gcc)
    add_custom_command(TARGET ps_init.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:ps_init.elf> ${CMAKE_CURRENT_BINARY_DIR}/ps_init.bin
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:ps_init.elf>
    )

    if(EXISTS "${FREESCOPE_LWIP_DIR}/src/core/init.c")
        set(LWIP_CORE_SRCS
            "${FREESCOPE_LWIP_DIR}/src/core/def.c"
            "${FREESCOPE_LWIP_DIR}/src/core/inet_chksum.c"
            "${FREESCOPE_LWIP_DIR}/src/core/init.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ip.c"
            "${FREESCOPE_LWIP_DIR}/src/core/mem.c"
            "${FREESCOPE_LWIP_DIR}/src/core/memp.c"
            "${FREESCOPE_LWIP_DIR}/src/core/netif.c"
            "${FREESCOPE_LWIP_DIR}/src/core/pbuf.c"
            "${FREESCOPE_LWIP_DIR}/src/core/stats.c"
            "${FREESCOPE_LWIP_DIR}/src/core/sys.c"
            "${FREESCOPE_LWIP_DIR}/src/core/tcp.c"
            "${FREESCOPE_LWIP_DIR}/src/core/tcp_in.c"
            "${FREESCOPE_LWIP_DIR}/src/core/tcp_out.c"
            "${FREESCOPE_LWIP_DIR}/src/core/timeouts.c"
            "${FREESCOPE_LWIP_DIR}/src/core/udp.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ipv4/etharp.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ipv4/icmp.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ipv4/ip4.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ipv4/ip4_addr.c"
            "${FREESCOPE_LWIP_DIR}/src/core/ipv4/ip4_frag.c"
            "${FREESCOPE_LWIP_DIR}/src/netif/ethernet.c"
        )
        add_library(lwip211 STATIC ${LWIP_CORE_SRCS})
        target_include_directories(lwip211 PUBLIC
            "${FREESCOPE_NET_DIR}/lwip_port"
            "${FREESCOPE_LWIP_DIR}/src/include"
            "${FREESCOPE_BSP_DIR}"
        )
        target_compile_options(lwip211 PRIVATE
            -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
            -O3 -ffreestanding -fno-builtin -Wno-unused-parameter -Wno-address
        )

        add_executable(net_server.elf
            net/net_main.c
            net/gem0_driver.c
            net/scope_proto.c
            net/ws_proto.c
            net/fs_scpi.c
            net/web_assets.c
            net/web_server.c
            net/scope_server.c
            net/lwip_port/sys_arch_baremetal.c
            bsp/cache.c
            bsp/gic.c
            bsp/memory.c
            bsp/mmu.c
            bsp/timer.c
            bsp/startup_net.S
            bsp/vectors_net.S
        )
        target_include_directories(net_server.elf PRIVATE
            "${FREESCOPE_NET_DIR}"
            "${FREESCOPE_NET_DIR}/lwip_port"
            "${FREESCOPE_BSP_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../storage/src"
        )
        target_compile_definitions(net_server.elf PRIVATE
            FREESCOPE_CACHE_MODE=2
            FREESCOPE_NET_DMA_NC_SECTION=0x080u
        )
        target_compile_options(net_server.elf PRIVATE
            -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
            -O3 -ffreestanding -fno-builtin
            -fno-exceptions -Wall -Wextra -Wshadow -Werror
        )
        target_link_options(net_server.elf PRIVATE
            -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
            -nostdlib -nostartfiles -nodefaultlibs
            "-T${CMAKE_CURRENT_SOURCE_DIR}/bsp/net_linker.ld"
            -Wl,--gc-sections -Wl,-Map=net_server.map
        )
        target_link_libraries(net_server.elf PRIVATE lwip211 gcc)
        add_custom_command(TARGET net_server.elf POST_BUILD
            COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:net_server.elf> ${CMAKE_CURRENT_BINARY_DIR}/net_server.bin
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:net_server.elf>
        )
    endif()
else()
    add_executable(host_ref host_ref/main.c app/scene_engine.c)
    target_include_directories(host_ref PRIVATE "${FREESCOPE_APP_DIR}")
    if(MSVC)
        target_compile_options(host_ref PRIVATE /W4)
    else()
        target_compile_options(host_ref PRIVATE -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
    endif()

    add_executable(net_proto_tests net/tests/net_proto_tests.c net/scope_proto.c net/ws_proto.c net/fs_scpi.c net/fs_ram_backend.c)
    target_include_directories(net_proto_tests PRIVATE "${FREESCOPE_NET_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../storage/src")
    if(MSVC)
        target_compile_options(net_proto_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(net_proto_tests PRIVATE -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror)
    endif()
endif()
