add_library(ble_server_esp32 EXCLUDE_FROM_ALL
    ble_server_esp32.cc
)

target_include_directories(ble_server_esp32
PUBLIC
    include
)

# NimBLE notifies the BLE thread when it has events, through an esp-idf internal (the NPL function
# table). Turn off to poll every 20 ms instead, e.g., if an esp-idf update breaks it
option(RADBUZZ_BLE_EVENT_DRIVEN "Wake the BLE thread on NimBLE events instead of polling" ON)

target_compile_definitions(ble_server_esp32
PRIVATE
    RADBUZZ_BLE_EVENT_DRIVEN=$<BOOL:${RADBUZZ_BLE_EVENT_DRIVEN}>
)

target_link_libraries(ble_server_esp32
PUBLIC
    idf::bt
    idf::nvs_flash
    radbuzz_interface
)
