#include "ble_handler.hh"

BleHandler::BleHandler(hal::IBleServer& server,
                       hal::IBleClient& client,
                       ApplicationState& state,
                       PostOffice<MSG::AllMessages>& post_office,
                       ImageCache& cache)
    : m_server(server)
    , m_state(state)
    , m_post_office(post_office)
    , m_image_cache(cache)
    , m_gadget_bridge_transport(server, m_gadget_bridge_protocol)
{
    m_king_shark_handler = std::make_unique<BleKingSharkHandler>(*this, client);
}

void
BleHandler::OnStartup()
{
    m_connection_listener = m_server.AttachConnectionListener([this](bool connected) {
        auto qw = m_state.CheckoutQueuedWriter<AS::bluetooth_connected, AS::navigation::active>();

        qw.Set<AS::bluetooth_connected>(connected);
        if (connected == false)
        {
            qw.Set<AS::navigation::active>(false);
        }
    });

    m_server.Start(GetNotifier());

    // Polled only if the server needs it. Others notify instead (see OnActivation)
    m_ble_poller = Defer([this]() { return m_server.PollEvents(); });

    m_client_startup = StartTimer(1s, [this]() {
        m_king_shark_handler->OnStartup();
        return std::nullopt;
    });
}

std::optional<milliseconds>
BleHandler::OnActivation()
{
    // For servers which notify. Polling servers are handled by the timer
    m_server.PollEvents();

    m_gadget_bridge_protocol.Poll();
    m_king_shark_handler->Update();

    return std::nullopt;
}
