#pragma once

#include "application_state.hh"
#include "hal/i_ble_server.hh"
#include "pooled_thread_base.hh"

/**
 * @brief Runs the BLE server, and keeps AS::bluetooth_connected up to date
 *
 * Attach it first to the BLE job pool, which then starts the server before the services
 * (e.g., GadgetBridge) on the pool. The server callbacks run in the context of this
 * pooled thread, so services shouldn't do work in them, but queue it and Awake() instead.
 */
class BleConnection : public PooledThreadBase
{
public:
    BleConnection(hal::IBleServer& server, ApplicationState& state);

private:
    // From PooledThreadBase
    void OnStartup() final;
    std::optional<milliseconds> OnActivation() final;

    hal::IBleServer& m_server;
    ApplicationState& m_state;

    ListenerCookie m_connection_listener;
    os::TimerHandle m_poller;
};
