#pragma once

#include "hal/i_ble.hh"
#include "hal/i_ble_client.hh"
#include "hal/i_ble_server.hh"

#include <esp_log.h>
#include <esp_nimble_cfg.h>
#include <host/ble_hs.h>
#include <memory>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <nvs_flash.h>
#include <optional>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/// The NimBLE stack, with the GATT server (e.g., GadgetBridge) and client (e.g., the BMS)
class BleServerEsp32 final : public hal::IBle, public hal::IBleServer, public hal::IBleClient
{
public:
    BleServerEsp32();
    ~BleServerEsp32() final;

    void Start(IEventNotifier& notifier) final;

    void SetEnabled(bool enabled) final;

    std::optional<milliseconds> PollEvents() final;

    bool WritePeerCharacteristic(uint16_t conn_handle,
                                 uint16_t value_handle,
                                 std::span<const uint8_t> data);
    bool ReadPeerCharacteristic(uint16_t conn_handle,
                                uint16_t value_handle,
                                hal::IBleClient::ICharacteristic::DataCallback cb);
    uint16_t ResolvePeerCccdHandle(uint16_t value_handle, uint16_t fallback_cccd_handle) const;
    bool RequestPeerNotificationSubscription(uint16_t conn_handle,
                                             uint16_t value_handle,
                                             uint16_t fallback_cccd_handle);
    void CancelPendingNotificationSubscription(uint16_t value_handle);
    bool EnablePeerNotifications(uint16_t conn_handle, uint16_t cccd_handle);
    void RegisterNotificationCallback(uint16_t value_handle,
                                      std::function<void(std::span<const uint8_t>)> cb);
    void UnregisterNotificationCallback(uint16_t value_handle);

private:
    struct WriteCharacteristic
    {
        ble_uuid128_t uuid {.u = {.type = BLE_UUID_TYPE_128}, .value = {}};
        struct ble_gatt_chr_def gatt_chr {};
        std::function<void(std::span<const uint8_t>)> cb;
        uint16_t val_handle {0};
    };

    ListenerCookie
    AttachConnectionListener(std::function<void(bool connected)> cb) final;

    void SetServiceUuid128(hal::Uuid128Span service_uuid) final;

    void AddWriteGattCharacteristics(hal::Uuid128Span uuid,
                                     std::function<void(std::span<const uint8_t>)> data) final;

    void AddNotifyGattCharacteristics(hal::Uuid128Span uuid) final;

    bool Notify(hal::Uuid128Span uuid, std::span<const uint8_t> data) final;

    void ScanForService(hal::Uuid128Span service_uuid,
                        const ScanFilter& filter,
                        const std::function<void(std::unique_ptr<IPeer>)>& cb) final;

    void AppAdvertise();
    void StartScanForCurrentServiceFilter();
    int BleGapEvent(struct ble_gap_event* event);
    bool ConnectIfPeerMatches(const struct ble_gap_disc_desc* disc);
    int PeerSvcDisced(uint16_t conn_handle,
                      const struct ble_gatt_error* error,
                      const struct ble_gatt_svc* service);
    int PeerChrDisced(uint16_t conn_handle,
                      const struct ble_gatt_error* error,
                      const struct ble_gatt_chr* chr);
    int PeerDscDisced(uint16_t conn_handle,
                      const struct ble_gatt_error* error,
                      uint16_t chr_val_handle,
                      const struct ble_gatt_dsc* dsc);
    int PeerWriteComplete(uint16_t conn_handle,
                          const struct ble_gatt_error* error,
                          struct ble_gatt_attr* attr);
    int PeerReadComplete(uint16_t conn_handle,
                         const struct ble_gatt_error* error,
                         struct ble_gatt_attr* attr);
    void FinalizePeerDiscovery(uint16_t conn_handle);
    int StartPeerSvcDiscovery(uint16_t conn_handle);
    int StartPeerChrDiscovery(uint16_t conn_handle);
    int StartPeerDscDiscovery(uint16_t conn_handle);
    int EnablePeerNotifications(uint16_t conn_handle);


    ble_uuid128_t m_service_uuid {.u = {.type = BLE_UUID_TYPE_128}, .value = {}};

    std::vector<std::unique_ptr<WriteCharacteristic>> m_characteristics;
    std::vector<std::unique_ptr<WriteCharacteristic>> m_notify_characteristics;

    std::optional<hal::Uuid128> m_peer_service_uuid;
    ScanFilter m_peer_scan_filter;
    std::function<void(std::unique_ptr<IPeer>)> m_peer_found_cb {[](auto x) {}};
    std::unordered_map<uint16_t, std::function<void(std::span<const uint8_t>)>>
        m_notification_callbacks;
    std::unordered_map<uint16_t, hal::IBleClient::ICharacteristic::DataCallback> m_read_callbacks;
    std::unordered_map<uint16_t, uint16_t> m_value_to_cccd_handle;
    std::unordered_set<uint16_t> m_pending_notification_subscriptions;

    uint16_t m_peer_conn_handle {BLE_HS_CONN_HANDLE_NONE};
    uint16_t m_server_conn_handle {BLE_HS_CONN_HANDLE_NONE};
    // Connected as seen by the listener: when the phone has subscribed to notifications
    bool m_server_subscribed {false};
    uint16_t m_peer_svc_start_handle {0};
    uint16_t m_peer_svc_end_handle {0};
    std::optional<hal::Uuid128> m_peer_char_uuid;
    uint16_t m_peer_chr_val_handle {0};
    uint16_t m_peer_cccd_handle {0};
    bool m_peer_connect_in_progress {false};
    bool m_peer_matched_requested_service {false};
    bool m_peer_reported_to_client {false};

    // Notified by NimBLE when there are events, instead of being polled
    bool m_event_driven {false};
    // Advertise and accept the phone, see SetEnabled()
    bool m_enabled {true};

    // Adaptations to the C interface
    uint8_t m_ble_addr_type {0};
    std::vector<struct ble_gatt_svc_def> m_gatt_svc_def;
    std::vector<struct ble_gatt_chr_def> m_ble_gatt_chr_defs;


    std::function<void(bool connected)> m_on_connection_changed {[](bool) {}};
};
