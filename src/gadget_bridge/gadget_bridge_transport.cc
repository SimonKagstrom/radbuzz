#include "gadget_bridge_transport.hh"

GadgetBridgeTransport::GadgetBridgeTransport(hal::IBleServer& server,
                                             GadgetBridgeProtocol& protocol,
                                             IEventNotifier& notifier,
                                             size_t max_line_length)
    : m_server(server)
    , m_protocol(protocol)
    , m_notifier(notifier)
    , m_line_collector(max_line_length)
{
    m_server.SetServiceUuid128(hal::detail::StringToUuid128(kServiceUuid));
    m_server.AddWriteGattCharacteristics(hal::detail::StringToUuid128(kRxCharacteristicUuid),
                                         [this](auto data) { OnData(data); });
    m_server.AddNotifyGattCharacteristics(hal::detail::StringToUuid128(kTxCharacteristicUuid));

    m_protocol.SetSender([this](auto data) {
        m_server.Notify(hal::detail::StringToUuid128(kTxCharacteristicUuid),
                        {reinterpret_cast<const uint8_t*>(data.data()), data.size()});
    });
}

void
GadgetBridgeTransport::OnData(std::span<const uint8_t> data)
{
    // In the context of the BLE server, so only collect the data here
    m_line_collector.Push({reinterpret_cast<const char*>(data.data()), data.size()});
    m_notifier.Notify();
}

void
GadgetBridgeTransport::Poll()
{
    while (auto line = m_line_collector.Poll())
    {
        m_protocol.PushLine(*line);
    }
}
