add_compile_options(-Wdouble-promotion)

add_subdirectory(ble_server_esp32)
add_subdirectory(wifi_client_esp32)

add_subdirectory(.. radbuzz)
add_subdirectory(../external/libmaelir/ports/esp32 libmaelir_esp32)

add_library(generated_application_state ALIAS radbuzz_application_state)
add_library(messages ALIAS radbuzz_messages)
add_library(filesystem_implementation ALIAS std_filesystem)
