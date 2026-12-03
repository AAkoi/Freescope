cmake_minimum_required(VERSION 3.16)
project(freescope_storage C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(littlefs_static STATIC
    third_party/littlefs/lfs.c
    third_party/littlefs/lfs_util.c
)
target_include_directories(littlefs_static PUBLIC third_party/littlefs)
target_compile_definitions(littlefs_static PUBLIC
    LFS_NO_MALLOC
    LFS_NO_DEBUG
    LFS_NO_WARN
    LFS_NO_ERROR
    LFS_NO_ASSERT
)

add_library(freescope_fsrpc STATIC
    fsrpc/fsrpc_proto.c
)
target_include_directories(freescope_fsrpc PUBLIC fsrpc)
target_compile_options(freescope_fsrpc PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(freescope_storage_core STATIC
    src/flash_layout.cpp
    src/flash_probe.cpp
    src/lfs_glue.cpp
    src/lfs_volume.cpp
    src/name_rules.cpp
    src/png_writer.cpp
    src/ttf_subset.cpp
    src/pdf_writer.cpp
    src/vfs.cpp
    src/remote_volume.cpp
    src/storage_service.cpp
    src/fs_backend_c.cpp
)
target_include_directories(freescope_storage_core PUBLIC src)
target_link_libraries(freescope_storage_core PUBLIC littlefs_static freescope_fsrpc)
target_compile_options(freescope_storage_core PRIVATE
    -Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti
)

add_library(freescope_storage_sim STATIC
    sim/flash_hal_sim.cpp
    sim/fake_stm32_sd.cpp
    sim/pc_storage_host.cpp
)
target_include_directories(freescope_storage_sim PUBLIC sim)
target_link_libraries(freescope_storage_sim PUBLIC freescope_storage_core)
target_compile_options(freescope_storage_sim PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(storage_phase1_tests tests/storage_phase1_tests.cpp)
target_link_libraries(storage_phase1_tests PRIVATE freescope_storage_sim)
target_compile_options(storage_phase1_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(storage_phase2_tests tests/storage_phase2_tests.cpp)
target_link_libraries(storage_phase2_tests PRIVATE freescope_storage_core)
target_compile_options(storage_phase2_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(storage_phase3_tests tests/storage_phase3_tests.cpp)
target_link_libraries(storage_phase3_tests PRIVATE freescope_storage_core)
target_compile_options(storage_phase3_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(storage_phase3_vfs_tests tests/storage_phase3_vfs_tests.cpp)
target_link_libraries(storage_phase3_vfs_tests PRIVATE freescope_storage_sim)
target_compile_options(storage_phase3_vfs_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(storage_phase4_tests
    tests/storage_phase4_tests.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../zynq/net/fs_scpi.c"
)
target_include_directories(storage_phase4_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../zynq/net")
target_link_libraries(storage_phase4_tests PRIVATE freescope_storage_sim)
target_compile_options(storage_phase4_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
