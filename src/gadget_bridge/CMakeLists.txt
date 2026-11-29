add_library(gadget_bridge EXCLUDE_FROM_ALL
    gadget_bridge.cc
    gadget_bridge_protocol.cc
    gadget_bridge_transport.cc
)

target_include_directories(gadget_bridge
PUBLIC
    include
)

target_link_libraries(gadget_bridge
PUBLIC
    application_state
    job_pool_thread
    nlohmann_json::nlohmann_json
    post_office
    radbuzz_messages
    # The hal/ interfaces, used in the headers
    radbuzz_interface
)
