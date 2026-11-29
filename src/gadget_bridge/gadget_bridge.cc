#include "gadget_bridge.hh"

GadgetBridge::GadgetBridge(hal::IBleServer& server,
                           ApplicationState& state,
                           PostOffice<MSG::AllMessages>& post_office,
                           size_t max_line_length)
    : m_protocol(GetTimerManager(), state, post_office, GetNotifier())
    , m_transport(server, m_protocol, GetNotifier(), max_line_length)
{
}

std::optional<milliseconds>
GadgetBridge::OnActivation()
{
    m_transport.Poll();
    m_protocol.Poll();

    return std::nullopt;
}
