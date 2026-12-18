#include "ble_server_host.hh"

ListenerCookie
BleServerHost::AttachConnectionListener(std::function<void(bool connected)> cb)
{
    m_connection_listener = cb;

    return ListenerCookie([this]() { m_connection_listener = [](auto) {}; });
}

void
BleServerHost::SetServiceUuid128(hal::Uuid128Span service_uuid)
{
}

void
BleServerHost::AddWriteGattCharacteristics(hal::Uuid128Span uuid,
                                           std::function<void(std::span<const uint8_t>)> data)
{
}

void
BleServerHost::AddNotifyGattCharacteristics(hal::Uuid128Span uuid)
{
}

bool
BleServerHost::Notify(hal::Uuid128Span uuid, std::span<const uint8_t> data)
{
    return true;
}

void
BleServerHost::Start(IEventNotifier& notifier)
{
    m_started = true;
    if (m_enabled)
    {
        m_connection_listener(true);
    }
}

void
BleServerHost::SetEnabled(bool enabled)
{
    // "Connected" whilst enabled
    if (m_started && enabled != m_enabled)
    {
        m_connection_listener(enabled);
    }
    m_enabled = enabled;
}

std::optional<milliseconds>
BleServerHost::PollEvents()
{
    // Nothing happens, so no need to poll
    return std::nullopt;
}
