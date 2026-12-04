cmake_minimum_required(VERSION 3.20)
project(FreescopeSimulator LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    SDL2
    URL https://codeload.github.com/libsdl-org/SDL/zip/refs/tags/release-2.30.12
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(SDL2)

set(LV_BUILD_CONF_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    lvgl
    URL https://codeload.github.com/lvgl/lvgl/zip/refs/tags/v9.3.0
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(lvgl)

target_link_libraries(lvgl PUBLIC SDL2::SDL2-static)

set(FONT_DATA_CPP "${CMAKE_CURRENT_BINARY_DIR}/font_data.cpp")
set(FONT_DATA_CONTENT "#include \"font_data.hpp\"\n\nnamespace freescope::ui {\n")
string(REPEAT "[0-9a-f][0-9a-f]" 16 font_row_pattern)
foreach(weight IN ITEMS Regular Medium)
    set(font_file "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/BarlowSemiCondensed-${weight}.ttf")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${font_file}")
    if(EXISTS "${font_file}")
        file(READ "${font_file}" font_hex HEX)
    else()
        set(font_hex "")
        message(WARNING "Missing ${font_file}. This face will use the LVGL built-in font.")
    endif()
    if(font_hex)
        string(REGEX REPLACE "(${font_row_pattern})" "\\1\n" font_rows "${font_hex}")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," font_bytes "${font_rows}")
        string(APPEND FONT_DATA_CONTENT "static const std::uint8_t ${weight}[] = {\n${font_bytes}\n};\nconst EmbeddedFont barlow${weight}{${weight}, sizeof(${weight})};\n")
    else()
        string(APPEND FONT_DATA_CONTENT "const EmbeddedFont barlow${weight}{nullptr, 0};\n")
    endif()
endforeach()
string(APPEND FONT_DATA_CONTENT "} // namespace freescope::ui\n")
file(GENERATE OUTPUT "${FONT_DATA_CPP}" CONTENT "${FONT_DATA_CONTENT}")

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../storage" "${CMAKE_CURRENT_BINARY_DIR}/storage")

file(GLOB FREESCOPE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pc_host/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/protocol_*.cpp")
file(GLOB FREESCOPE_SCOPE_MODEL_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scope_model*.cpp")
add_executable(freescope_simulator ${FREESCOPE_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/../ch32/src/ch32_bridge.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../zynq/c4/capture_pipeline.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../zynq/c4/deep_memory.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/analog_source.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/front_end.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/hmcad1511.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/pl_calibration.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/trigger_engine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/acquisition.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/measurements.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/display_dsp.cpp"
    "${FONT_DATA_CPP}")
target_include_directories(freescope_simulator PRIVATE src "${CMAKE_CURRENT_SOURCE_DIR}/../ch32/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src")
target_link_libraries(freescope_simulator PRIVATE lvgl::lvgl SDL2::SDL2-static freescope_storage_sim)

file(GLOB FREESCOPE_RENDER_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core_*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scope_*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui_*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/view_*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/waveform_*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src/protocol_*.cpp")
add_executable(render_tests tests/render_tests.cpp ${FREESCOPE_RENDER_TEST_SOURCES} "${FONT_DATA_CPP}")
target_sources(render_tests PRIVATE ../zynq/c4/rgb565_waveform.cpp ../zynq/c4/deep_memory.cpp
    ../dsp/src/display_dsp.cpp)
target_include_directories(render_tests PRIVATE src ../dsp/src ../zynq/bsp)
target_link_libraries(render_tests PRIVATE lvgl::lvgl SDL2::SDL2-static)
if(MSVC)
    target_compile_options(render_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(render_tests PRIVATE -UNDEBUG)
endif()
if(WIN32)
    target_link_libraries(freescope_simulator PRIVATE dwmapi psapi ws2_32)
else()
    target_link_libraries(freescope_simulator PRIVATE pthread)
endif()

add_executable(pc_host_tests
    tests/pc_host_tests.cpp
    src/pc_host/wave_protocol.cpp
    src/pc_host/frame_recorder.cpp
    src/pc_host/mock_usb_transport.cpp
    src/pc_host/tcp_debug_transport.cpp
    src/pc_host/usb3_transport.cpp
    src/pc_host/usb3_virtual_device.cpp
    ../ch32/src/ch32_bridge.c
    ${FREESCOPE_SCOPE_MODEL_SOURCES}
    src/scope_dialog.cpp
    src/scope_format.cpp
    src/core_fft.cpp
    src/core_storage.cpp
    src/core_bus.cpp
    ../dsp/src/protocol_common.cpp
    ../dsp/src/protocol_uart.cpp
    ../dsp/src/protocol_i2c.cpp
    ../dsp/src/protocol_spi.cpp
    ../dsp/src/protocol_can.cpp
    ../dsp/src/protocol_lin.cpp
)
target_include_directories(pc_host_tests PRIVATE src "${CMAKE_CURRENT_SOURCE_DIR}/../ch32/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../dsp/src")
if(WIN32)
    target_link_libraries(pc_host_tests PRIVATE ws2_32)
else()
    target_link_libraries(pc_host_tests PRIVATE pthread)
endif()
if(MSVC)
    target_compile_options(pc_host_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(pc_host_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(MSVC)
    target_compile_options(freescope_simulator PRIVATE /W4 /permissive-)
else()
    target_compile_options(freescope_simulator PRIVATE -Wall -Wextra -Wpedantic)
    file(GLOB FREESCOPE_PORTABLE CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/scope_dialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/scope_format.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core_*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/waveform_*.cpp")
    set_source_files_properties(${FREESCOPE_SCOPE_MODEL_SOURCES} ${FREESCOPE_PORTABLE} PROPERTIES COMPILE_OPTIONS
        "-fno-exceptions;-fno-rtti;-Wconversion;-Wdouble-promotion;-Wshadow")
endif()

add_custom_command(TARGET freescope_simulator POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/OFL.txt"
            "$<TARGET_FILE_DIR:freescope_simulator>/Barlow-OFL.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/OFL-NotoSansSC.txt"
            "$<TARGET_FILE_DIR:freescope_simulator>/NotoSansSC-OFL.txt"
)
