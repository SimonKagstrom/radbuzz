#pragma once

#include "event_notifier.hh"
#include "listener_cookie.hh"
#include "time.hh"
#include "uuid_helper.hh"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace hal
{

class IBleServer
{
public:
    virtual ~IBleServer() = default;

    virtual ListenerCookie
    AttachConnectionListener(std::function<void(bool connected)> cb) = 0;

    virtual void SetServiceUuid128(Uuid128Span service_uuid) = 0;

    virtual void
    AddWriteGattCharacteristics(Uuid128Span uuid,
                                std::function<void(std::span<const uint8_t>)> data_cb) = 0;

    /// Add a characteristic which the peer can subscribe to notifications from
    virtual void AddNotifyGattCharacteristics(Uuid128Span uuid) = 0;

    /// Send data as notifications on a characteristic added with AddNotifyGattCharacteristics.
    /// Split into several notifications if larger than the MTU.
    virtual bool Notify(Uuid128Span uuid, std::span<const uint8_t> data) = 0;

    /**
     * @brief Start the BLE server
     *
     * @param notifier notified when there are events to handle with PollEvents, by servers
     * which don't need polling
     */
    virtual void Start(IEventNotifier& notifier) = 0;

    /**
     * @brief Handle pending BLE events, i.e., call the callbacks, on the calling thread
     *
     * @return when to call this again, or nullopt if the server instead notifies when there
     * are events (which saves power by not waking up periodically)
     */
    virtual std::optional<milliseconds> PollEvents() = 0;
};

} // namespace hal
