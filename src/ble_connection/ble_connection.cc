#include "ble_connection.hh"

BleConnection::BleConnection(hal::IBleServer& server, ApplicationState& state)
    : m_server(server)
    , m_state(state)
{
}

void
BleConnection::OnStartup()
{
    m_connection_listener = m_server.AttachConnectionListener(
        [this](bool connected) { m_state.Set<AS::bluetooth_connected>(connected); });

    m_server.Start(GetNotifier());

    // Polled only if the server needs it. Others notify instead (see OnActivation)
    m_poller = StartTimer(0ms, [this]() { return m_server.PollEvents(); });
}

std::optional<milliseconds>
BleConnection::OnActivation()
{
    // For servers which notify. Polling servers are handled by the timer
    m_server.PollEvents();

    return std::nullopt;
}
