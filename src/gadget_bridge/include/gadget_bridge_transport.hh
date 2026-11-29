#pragma once

#include "gadget_bridge_protocol.hh"
#include "hal/i_ble_server.hh"
#include "line_collector.hh"

// Nordic UART service, as used by Bangle.js (and thereby Gadgetbridge)
constexpr auto kServiceUuid = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
// Written by the phone
constexpr auto kRxCharacteristicUuid = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
// Notifications to the phone
constexpr auto kTxCharacteristicUuid = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

class GadgetBridgeTransport
{
public:
    /**
     * @param notifier notified when data has arrived, to be handled with Poll
     * @param max_line_length the longest line from the phone, which bounds the memory used
     * for receiving and parsing it. Gadgetbridge notifications can be long
     */
    GadgetBridgeTransport(hal::IBleServer& server,
                          GadgetBridgeProtocol& protocol,
                          IEventNotifier& notifier,
                          size_t max_line_length = LineCollector::kDefaultMaxLineLength);

    /// Pass the received lines to the protocol
    void Poll();

private:
    void OnData(std::span<const uint8_t> data);

    hal::IBleServer& m_server;
    GadgetBridgeProtocol& m_protocol;
    IEventNotifier& m_notifier;
    LineCollector m_line_collector;
};
