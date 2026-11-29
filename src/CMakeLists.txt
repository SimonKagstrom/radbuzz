add_subdirectory(app_simulator)
add_subdirectory(ble_server_host)
add_subdirectory(buzz_handler)
add_subdirectory(gps_reader)
add_subdirectory(image_cache)
add_subdirectory(input)
add_subdirectory(king_shark_bms)
add_subdirectory(speedometer_handler)
add_subdirectory(storage)
add_subdirectory(temperature_monitor)
add_subdirectory(tile_cache)
add_subdirectory(traccar_uploader)
add_subdirectory(trip_compactor)
add_subdirectory(trip_computer)
add_subdirectory(trip_log)
add_subdirectory(trip_recorder)
add_subdirectory(user_interface)
add_subdirectory(vesc_can_bus_handler)
add_subdirectory(wgs84_to_osm_point)
add_subdirectory(wifi_handler)

add_library(radbuzz_interface INTERFACE)

target_include_directories(radbuzz_interface INTERFACE
    include
)

target_link_libraries(radbuzz_interface INTERFACE
    libmaelir_interface
)
