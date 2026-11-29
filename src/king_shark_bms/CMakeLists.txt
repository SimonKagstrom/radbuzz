generate_state_machine(king_shark_packet_protocol_state_machine king_shark_packet_protocol_state_machine.md)

add_library(king_shark_bms EXCLUDE_FROM_ALL
    king_shark_bms.cc
    king_shark_packet_protocol.cc
)

target_include_directories(king_shark_bms
PUBLIC
    include
)

target_link_libraries(king_shark_bms
PUBLIC
    application_state
    job_pool_thread
    king_shark_packet_protocol_state_machine
    # The hal/ interfaces, used in the headers
    radbuzz_interface
)
