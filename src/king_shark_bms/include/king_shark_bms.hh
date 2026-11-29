#pragma once

#include "application_state.hh"
#include "hal/i_ble_client.hh"
#include "king_shark_packet_protocol.hh"
#include "pooled_thread_base.hh"

/**
 * @brief The King Shark BMS, read over BLE
 *
 * Runs on the BLE job pool, after the BleConnection which starts the BLE stack.
 */
class KingSharkBms : public PooledThreadBase
{
public:
    KingSharkBms(ApplicationState& state, hal::IBleClient& ble_client);

private:
    // From PooledThreadBase
    void OnStartup() final;
    std::optional<milliseconds> OnActivation() final;

    void StartScan();
    void HandlePacket(std::span<const uint8_t> packet);

    ApplicationState& m_state;
    hal::IBleClient& m_ble_client;

    KingSharkPacketProtocol m_packet_protocol;

    std::unique_ptr<hal::IBleClient::IPeer> m_battery_peer;
    hal::IBleClient::ICharacteristic* m_battery_cmd_char {nullptr};

    os::TimerHandle m_startup_timer;
    os::TimerHandle m_poll_timer;
    os::TimerHandle m_invalidate_timer;
};
