#pragma once

#include "application_state.hh"
#include "gadget_bridge_protocol.hh"
#include "gadget_bridge_transport.hh"
#include "hal/i_ble_server.hh"
#include "messages.hh"
#include "pooled_thread_base.hh"
#include "post_office.hh"

/**
 * @brief Gadgetbridge, i.e., notifications, calls and navigation from the phone
 *
 * Runs on the BLE job pool, after the BleConnection. Registers its characteristics with the
 * server on construction, i.e., before the server is started.
 */
class GadgetBridge : public PooledThreadBase
{
public:
    /// @param max_line_length see GadgetBridgeTransport
    GadgetBridge(hal::IBleServer& server,
                 ApplicationState& state,
                 PostOffice<MSG::AllMessages>& post_office,
                 size_t max_line_length = LineCollector::kDefaultMaxLineLength);

private:
    // From PooledThreadBase
    std::optional<milliseconds> OnActivation() final;

    GadgetBridgeProtocol m_protocol;
    GadgetBridgeTransport m_transport;
};
