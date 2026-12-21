#pragma once

#include "configuration_settings.hh"
#include "hal/i_wifi_client.hh"
#include "timer_manager.hh"
#include "wifi_connect_state_machine_base.hh"

#include <atomic>
#include <string>

struct WifiConnectorStateData : WifiConnectStateMachineData
{
    struct Connect : WifiConnectStateMachineData::Connect
    {
        os::TimerHandle timer;
    };

    struct RetryConnect : WifiConnectStateMachineData::RetryConnect
    {
        os::TimerHandle timer;
    };
};

// Connects to one network, with retries, for the Connecting state of the wifi handler. See
// wifi_connect_state_machine.md
class WifiConnector : public WifiConnectStateMachineBase<WifiConnector, WifiConnectorStateData>
{
public:
    enum class Result
    {
        kPending,
        kSucceeded,
        kFailed,
    };

    // The link flags are set from the wifi client callback (by the wifi handler)
    WifiConnector(hal::IWifiClient& wifi_client,
                  os::TimerManager& timer_manager,
                  const std::atomic_bool& link_up,
                  std::atomic_bool& link_down_event,
                  WifiSsidNetwork network);

    // Stops an ongoing connection attempt, e.g., when leaving for a requested network
    ~WifiConnector();

    // Run the state machine
    Result EvaluateConnection();

    const std::string& Ssid() const;

private:
    friend WifiConnectStateMachineBase;

    // Until there is an IP address, which also covers e.g., DHCP
    static constexpr auto kConnectTimeout = 13s;
    static constexpr auto kRetryConnectTime = 5s;
    static constexpr auto kMaxConnectRetries = 3;

    // WifiConnectStateMachineBase, see wifi_connect_state_machine.md
    Connect::Next Evaluate(Connect& state);
    Abort::Next Evaluate(Abort&);
    RetryConnect::Next Evaluate(RetryConnect& state);
    Succeeded::Next Evaluate(Succeeded&);
    Failed::Next Evaluate(Failed&);

    void Enter(Connect& state);
    void Enter(Abort&);
    void Enter(RetryConnect& state);
    void Enter(Failed&);

    void OnTransition(State from, State to);


    hal::IWifiClient& m_wifi_client;
    os::TimerManager& m_timer_manager;
    const std::atomic_bool& m_link_up;
    std::atomic_bool& m_link_down_event;

    const WifiSsidNetwork m_network;
    unsigned m_retries {0};
};
