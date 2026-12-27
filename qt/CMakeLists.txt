cmake_minimum_required(VERSION 3.21)
project(radbuzz_qt LANGUAGES CXX C ASM)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)

# Qt setup
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Ignore some irritating warnings on MacOS
if(APPLE)
    add_link_options(-Wl,-no_warn_duplicate_libraries)

    # https://stackoverflow.com/questions/4929255/building-static-libraries-on-mac-using-cmake-and-gcc
    set(CMAKE_C_ARCHIVE_CREATE "<CMAKE_AR> Scr <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> Scr <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_C_ARCHIVE_FINISH "<CMAKE_RANLIB> -no_warning_for_no_symbols -c <TARGET>")
    set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> -no_warning_for_no_symbols -c <TARGET>")
endif()

add_compile_options(-Wall)

# Enable sanitizers in debug builds
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-fsanitize=address,undefined -g)
    add_link_options(-fsanitize=address,undefined -g)
else()
    add_compile_options(-g)
    add_link_options(-g)
endif()

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
# ETL is via FetchContent

add_subdirectory(.. radbuzz)
add_subdirectory(../external/libmaelir/ports/qt libradbuzz_qt)
add_subdirectory(wifi_client_host)


add_library(filesystem_implementation ALIAS std_filesystem)
add_library(display_properties ALIAS display_800x480)
add_library(generated_application_state ALIAS radbuzz_application_state)
add_library(messages ALIAS radbuzz_messages)

add_executable(radbuzz_qt
    simulator_main.cc
    simulator_mainwindow.ui
    simulator_mainwindow.cc
    speedometer_qt.cc
    display_qt.cc
)

target_link_libraries(radbuzz_qt
    display_qt
    os_implementation
    app_simulator
    user_interface
    blitter_host
    ble_connection
    ble_server_host
    ble_server_qt
    geographic_brightness_controller
    gadget_bridge
    git_version_header
    king_shark_bms
    lvgl
    opportunistic_semaphore
    gpio_host
    nvm_host
    input
    pm_host
    buzz_handler
    clock_handler
    job_pool_thread
    vesc_can_bus_handler
    tile_cache
    traccar_uploader
    trip_compactor
    trip_computer
    trip_recorder
    speedometer_handler
    gps_reader
    storage
    temperature_monitor
    ota_updater_host
    ota_updater
    wifi_handler
    wifi_client_host
    Qt6::Widgets
)

if(APPLE)
    # macOS requires a Bluetooth usage description, also for executables without a bundle
    target_link_options(radbuzz_qt PRIVATE
        -Wl,-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_SOURCE_DIR}/Info.plist
    )
    set_property(TARGET radbuzz_qt APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist)
    qt_import_plugins(radbuzz_qt INCLUDE Qt6::QDarwinBluetoothPermissionPlugin)
endif()
