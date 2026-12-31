set(TOP ${CMAKE_CURRENT_LIST_DIR}/../)
include(${TOP}/external/libmaelir/cmake/generate_application_state.cmake)

generate_application_state(radbuzz_application_state
    # All of libmaelir's, since radbuzz uses all of them
    BASE
        common_application_state
        battery_application_state
        bluetooth_application_state
        brightness_application_state
        disk_volume_application_state
        gadget_bridge_application_state
        gps_application_state
        ota_application_state
        wifi_application_state
    FILES
        parameters.yml
        application_state.yml
)

target_link_libraries(radbuzz_application_state
PUBLIC
    wgs84_to_osm_point
)

target_include_directories(radbuzz_application_state
PUBLIC
    include
)
