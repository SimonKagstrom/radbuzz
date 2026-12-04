cmake_minimum_required (VERSION 3.21)

set(CCACHE_ENABLE ON CACHE BOOL "Enable ccache for ESP-IDF builds" FORCE)

# Include for ESP-IDF build system functions
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
#include($ENV{IDF_PATH}/tools/cmake/idf.cmake)

# Only process main and the components it requires, instead of all of esp-idf
idf_build_set_property(MINIMAL_BUILD ON)

project (radbuzz_waveshare_p4_4_3 LANGUAGES CXX C ASM)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)

add_compile_options(-Wall)

include(../idf_compile_options.cmake)
include(../../external/libmaelir/cmake/stack_usage.cmake)
stack_usage_analysis(${CMAKE_PROJECT_NAME}.elf WARNING_LIMIT 1024 COUNT 5)

add_subdirectory(.. target)
add_subdirectory(../../external/libmaelir/ports/esp32/st7701_esp32 libmaelir_target_display)
add_library(display_properties ALIAS display_800x480)

target_link_libraries(lvgl
PRIVATE
    idf::driver
    idf::esp_driver_ppa
    idf::esp_mm
)
