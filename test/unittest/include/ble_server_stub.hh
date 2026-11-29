#pragma once

#include "hal/i_ble_server.hh"
#include "test.hh"

#include <map>
#include <string>

/// A BLE server, where the tests inject data and connection changes
class BleServerStub : public hal::IBleServer
{
public:
    void Inject(auto uuid, const std::string& data)
    {
        Inject(uuid, {reinterpret_cast<const uint8_t*>(data.data()), data.size()});
    }

    void Inject(auto uuid, std::span<const uint8_t> data)
    {
        auto uuid128 = hal::detail::StringToUuid128(uuid);
        REQUIRE(m_uuid_cb.find(uuid128[0]) != m_uuid_cb.end());

        m_uuid_cb[uuid128[0]](data);
    }

    void SetConnected(bool connected)
    {
        m_on_connection_changed(connected);
    }

    std::map<uint8_t, std::string> notified;

    // Polling isn't needed by default
    std::optional<milliseconds> poll_interval;
    unsigned polls {0};
    IEventNotifier* notifier {nullptr};

private:
    ListenerCookie AttachConnectionListener(std::function<void(bool connected)> cb) final
    {
        m_on_connection_changed = std::move(cb);

        return ListenerCookie([this]() { m_on_connection_changed = [](bool) { /* NOP */ }; });
    }

    void SetServiceUuid128(hal::Uuid128Span service_uuid) final
    {
    }

    void AddWriteGattCharacteristics(hal::Uuid128Span uuid,
                                     std::function<void(std::span<const uint8_t>)> data) final
    {
        // For now assume they are unique
        REQUIRE(m_uuid_cb.find(uuid[0]) == m_uuid_cb.end());
        m_uuid_cb[uuid[0]] = data;
    }

    void AddNotifyGattCharacteristics(hal::Uuid128Span uuid) final
    {
    }

    bool Notify(hal::Uuid128Span uuid, std::span<const uint8_t> data) final
    {
        notified[uuid[0]] += std::string(reinterpret_cast<const char*>(data.data()), data.size());
        return true;
    }

    void Start(IEventNotifier& event_notifier) final
    {
        notifier = &event_notifier;
    }

    std::optional<milliseconds> PollEvents() final
    {
        polls++;
        return poll_interval;
    }

    std::map<uint8_t, std::function<void(std::span<const uint8_t>)>> m_uuid_cb;
    std::function<void(bool connected)> m_on_connection_changed {[](bool) { /* NOP */ }};
};
