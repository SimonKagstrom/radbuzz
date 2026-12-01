cmake_minimum_required (VERSION 3.21)

set(CCACHE_ENABLE ON CACHE BOOL "Enable ccache for ESP-IDF builds" FORCE)

# Include for ESP-IDF build system functions
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
#include($ENV{IDF_PATH}/tools/cmake/idf.cmake)

project (radbuzz_esp32p4 LANGUAGES CXX C ASM)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)

include(../idf_compile_options.cmake)
include(../../external/libmaelir/cmake/stack_usage.cmake)
stack_usage_analysis(${CMAKE_PROJECT_NAME}.elf WARNING_LIMIT 1024 COUNT 5)

add_subdirectory(.. target)
add_subdirectory(../../external/libmaelir/ports/esp32/jd9365_esp32 libmaelir_target_display)
add_library(display_properties ALIAS display_800x800)

target_link_libraries(lvgl
PRIVATE
    idf::driver
    idf::esp_driver_ppa
    idf::esp_mm
)
