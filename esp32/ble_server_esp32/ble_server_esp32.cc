// From https://github.com/SIMS-IOT-Devices/FreeRTOS-ESP-IDF-BLE-Server/blob/main/proj3.c
#include "ble_server_esp32.hh"
//#include <esp_nimble_hci.h>

#include <algorithm>
#include <esp_err.h>
#include <esp_mac.h>
#include <fmt/format.h>
#include <string>
extern "C" {
#include <services/ans/ble_svc_ans.h>

// Not declared in any public header
void ble_store_config_init(void);
}
namespace
{

constexpr auto kBluetoothBaseUuid =
    hal::detail::StringToUuid128("00000000-0000-1000-8000-00805f9b34fb");

constexpr hal::Uuid128
UuidFrom16(uint16_t value)
{
    auto uuid = kBluetoothBaseUuid;
    uuid[12] = static_cast<uint8_t>(value & 0xff);
    uuid[13] = static_cast<uint8_t>((value >> 8) & 0xff);
    return uuid;
}

constexpr hal::Uuid128
UuidFrom32(uint32_t value)
{
    auto uuid = kBluetoothBaseUuid;
    uuid[12] = static_cast<uint8_t>(value & 0xff);
    uuid[13] = static_cast<uint8_t>((value >> 8) & 0xff);
    uuid[14] = static_cast<uint8_t>((value >> 16) & 0xff);
    uuid[15] = static_cast<uint8_t>((value >> 24) & 0xff);
    return uuid;
}

constexpr auto kPreferredPeerCharacteristicUuid = UuidFrom16(0xffe1);

constexpr hal::Uuid128
UuidFromBle(const ble_uuid_t& uuid)
{
    switch (uuid.type)
    {
    case BLE_UUID_TYPE_16:
        return UuidFrom16(le16toh(reinterpret_cast<const ble_uuid16_t&>(uuid).value));
    case BLE_UUID_TYPE_32:
        return UuidFrom32(le32toh(reinterpret_cast<const ble_uuid32_t&>(uuid).value));
    case BLE_UUID_TYPE_128: {
        hal::Uuid128 result {};
        std::copy(std::begin(reinterpret_cast<const ble_uuid128_t&>(uuid).value),
                  std::end(reinterpret_cast<const ble_uuid128_t&>(uuid).value),
                  result.begin());
        return result;
    }
    default:
        return {};
    }
}

constexpr bool
UuidEquals(const hal::Uuid128& lhs, const hal::Uuid128& rhs)
{
    return std::equal(lhs.begin(), lhs.end(), rhs.begin());
}

void
PrintUuid(const hal::Uuid128& uuid)
{
    printf("Service UUID: ");
    for (auto byte : uuid)
    {
        printf("%02x", byte);
    }
    printf("\n");
}

class Characteristic : public hal::IBleClient::ICharacteristic
{
public:
    Characteristic(BleServerEsp32& parent,
                   uint16_t conn_handle,
                   hal::Uuid128 uuid,
                   uint16_t value_handle,
                   uint16_t cccd_handle)
        : m_parent(parent)
        , m_conn_handle(conn_handle)
        , m_uuid(uuid)
        , m_value_handle(value_handle)
        , m_cccd_handle(cccd_handle)
    {
    }

    hal::Uuid128 GetUuid() const final
    {
        return m_uuid;
    }

    bool Write(std::span<const uint8_t> data) final
    {
        return m_parent.WritePeerCharacteristic(m_conn_handle, m_value_handle, data);
    }

    bool Read(DataCallback cb) final
    {
        return m_parent.ReadPeerCharacteristic(m_conn_handle, m_value_handle, std::move(cb));
    }

    bool Subscribe(DataCallback cb) final
    {
        m_parent.RegisterNotificationCallback(m_value_handle, std::move(cb));
        return m_parent.RequestPeerNotificationSubscription(
            m_conn_handle, m_value_handle, m_cccd_handle);
    }

    void Unsubscribe() final
    {
        m_parent.UnregisterNotificationCallback(m_value_handle);
        m_parent.CancelPendingNotificationSubscription(m_value_handle);

        auto cccd_handle = m_parent.ResolvePeerCccdHandle(m_value_handle, m_cccd_handle);
        if (cccd_handle == 0 || m_conn_handle == BLE_HS_CONN_HANDLE_NONE)
        {
            return;
        }

        uint8_t notify_disable[2] = {0x00, 0x00};
        ble_gattc_write_flat(
            m_conn_handle,
            cccd_handle,
            notify_disable,
            sizeof(notify_disable),
            [](uint16_t, const struct ble_gatt_error*, struct ble_gatt_attr*, void*) { return 0; },
            nullptr);
    }

private:
    BleServerEsp32& m_parent;
    const uint16_t m_conn_handle;
    const hal::Uuid128 m_uuid;
    const uint16_t m_value_handle;
    uint16_t m_cccd_handle;
};

class Service : public hal::IBleClient::IService
{
public:
    Service(hal::Uuid128 uuid, std::vector<std::unique_ptr<Characteristic>> characteristics)
        : m_uuid(uuid)
        , m_characteristics(std::move(characteristics))
    {
    }

    hal::Uuid128 GetUuid() const final
    {
        return m_uuid;
    }

    std::vector<hal::IBleClient::ICharacteristic*> GetCharacteristics() final
    {
        std::vector<hal::IBleClient::ICharacteristic*> characteristics;
        characteristics.reserve(m_characteristics.size());

        for (auto& characteristic : m_characteristics)
        {
            characteristics.push_back(characteristic.get());
        }

        return characteristics;
    }

private:
    const hal::Uuid128 m_uuid;
    std::vector<std::unique_ptr<Characteristic>> m_characteristics;
};


class Peer : public hal::IBleClient::IPeer
{
public:
    Peer(uint16_t conn_handle, BleServerEsp32& parent, std::unique_ptr<Service> service)
        : m_conn_handle(conn_handle)
        , m_parent(parent)
        , m_services()
    {
        m_services.push_back(std::move(service));
    }

    bool IsConnected() const final
    {
        return m_conn_handle != BLE_HS_CONN_HANDLE_NONE;
    }

    void Disconnect() final
    {
        if (m_conn_handle != BLE_HS_CONN_HANDLE_NONE)
        {
            ble_gap_terminate(m_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
    }

    std::vector<hal::IBleClient::IService*> GetServices() final
    {
        std::vector<hal::IBleClient::IService*> services;
        services.reserve(m_services.size());

        for (auto& service : m_services)
        {
            services.push_back(service.get());
        }

        return services;
    }

private:
    const uint16_t m_conn_handle;
    BleServerEsp32& m_parent;
    std::vector<std::unique_ptr<Service>> m_services;
};


BleServerEsp32* g_server;

// Turned off with -DRADBUZZ_BLE_EVENT_DRIVEN=OFF, see CMakeLists.txt
constexpr auto kEventDriven = RADBUZZ_BLE_EVENT_DRIVEN != 0;
// When polling
constexpr auto kPollInterval = 20ms;

IEventNotifier* g_eventq_notifier;
void (*g_real_eventq_put)(struct ble_npl_eventq*, struct ble_npl_event*);

// Wakes the BLE thread when NimBLE has work for it. The NimBLE host thereby runs on that
// thread like when polling, but without the periodic wakeups
void
EventqPutAndNotify(struct ble_npl_eventq* evq, struct ble_npl_event* ev)
{
    g_real_eventq_put(evq, ev);

    if (evq != nimble_port_get_dflt_eventq())
    {
        return;
    }

    if (xPortInIsrContext())
    {
        if (g_eventq_notifier->NotifyFromIsr())
        {
            portYIELD_FROM_ISR();
        }
    }
    else
    {
        g_eventq_notifier->Notify();
    }
}

/**
 * @brief Make NimBLE notify when it has events. Uses an esp-idf internal (the NPL function
 * table, which exists for ROM compatibility), so fails gracefully if it's unavailable.
 *
 * @return true if installed
 */
bool
InstallEventqHook(IEventNotifier& notifier)
{
    auto funcs = npl_freertos_funcs_get();
    if (funcs == nullptr || funcs->p_ble_npl_eventq_put == nullptr)
    {
        return false;
    }

    g_eventq_notifier = &notifier;
    g_real_eventq_put = funcs->p_ble_npl_eventq_put;
    funcs->p_ble_npl_eventq_put = EventqPutAndNotify;

    return true;
}

void
UninstallEventqHook()
{
    auto funcs = npl_freertos_funcs_get();
    if (funcs && funcs->p_ble_npl_eventq_put == EventqPutAndNotify)
    {
        funcs->p_ble_npl_eventq_put = g_real_eventq_put;
    }
}

} // namespace

BleServerEsp32::BleServerEsp32()
{
    g_server = this;
}


BleServerEsp32::~BleServerEsp32()
{
    if (m_event_driven)
    {
        UninstallEventqHook();
    }
    g_server = nullptr;
}

bool
BleServerEsp32::WritePeerCharacteristic(uint16_t conn_handle,
                                        uint16_t value_handle,
                                        std::span<const uint8_t> data)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || value_handle == 0)
    {
        return false;
    }

    auto rc = ble_gattc_write_flat(
        conn_handle,
        value_handle,
        data.data(),
        data.size(),
        [](uint16_t conn_handle,
           const struct ble_gatt_error* error,
           struct ble_gatt_attr* attr,
           void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerWriteComplete(conn_handle, error, attr);
        },
        this);

    return rc == 0;
}

bool
BleServerEsp32::ReadPeerCharacteristic(uint16_t conn_handle,
                                       uint16_t value_handle,
                                       hal::IBleClient::ICharacteristic::DataCallback cb)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || value_handle == 0)
    {
        return false;
    }

    m_read_callbacks[value_handle] = std::move(cb);

    auto rc = ble_gattc_read(
        conn_handle,
        value_handle,
        [](uint16_t ch, const struct ble_gatt_error* error, struct ble_gatt_attr* attr, void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerReadComplete(ch, error, attr);
        },
        this);

    if (rc != 0)
    {
        m_read_callbacks.erase(value_handle);
    }

    return rc == 0;
}

uint16_t
BleServerEsp32::ResolvePeerCccdHandle(uint16_t value_handle, uint16_t fallback_cccd_handle) const
{
    if (auto it = m_value_to_cccd_handle.find(value_handle); it != m_value_to_cccd_handle.end())
    {
        return it->second;
    }

    return fallback_cccd_handle;
}

bool
BleServerEsp32::RequestPeerNotificationSubscription(uint16_t conn_handle,
                                                    uint16_t value_handle,
                                                    uint16_t fallback_cccd_handle)
{
    auto cccd_handle = ResolvePeerCccdHandle(value_handle, fallback_cccd_handle);
    if (cccd_handle == 0)
    {
        m_pending_notification_subscriptions.insert(value_handle);
        return true;
    }

    m_pending_notification_subscriptions.erase(value_handle);
    return EnablePeerNotifications(conn_handle, cccd_handle);
}

void
BleServerEsp32::CancelPendingNotificationSubscription(uint16_t value_handle)
{
    m_pending_notification_subscriptions.erase(value_handle);
}

void
BleServerEsp32::RegisterNotificationCallback(uint16_t value_handle,
                                             std::function<void(std::span<const uint8_t>)> cb)
{
    m_notification_callbacks[value_handle] = std::move(cb);
}

void
BleServerEsp32::UnregisterNotificationCallback(uint16_t value_handle)
{
    m_notification_callbacks.erase(value_handle);
}

bool
BleServerEsp32::EnablePeerNotifications(uint16_t conn_handle, uint16_t cccd_handle)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || cccd_handle == 0)
    {
        return false;
    }

    uint8_t notify_enable[2] = {0x01, 0x00};
    auto rc = ble_gattc_write_flat(
        conn_handle,
        cccd_handle,
        notify_enable,
        sizeof(notify_enable),
        [](uint16_t ch, const struct ble_gatt_error* error, struct ble_gatt_attr* attr, void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerWriteComplete(ch, error, attr);
        },
        this);

    return rc == 0;
}

ListenerCookie
BleServerEsp32::AttachConnectionListener(std::function<void(bool connected)> cb)
{
    m_on_connection_changed = std::move(cb);

    return ListenerCookie([this]() { m_on_connection_changed = [](bool) {}; });
}

void
BleServerEsp32::SetServiceUuid128(hal::Uuid128Span service_uuid)
{
    memcpy(m_service_uuid.value, service_uuid.data(), service_uuid.size());
}

void
BleServerEsp32::AddWriteGattCharacteristics(hal::Uuid128Span uuid,
                                            std::function<void(std::span<const uint8_t>)> cb)
{
    auto w = std::make_unique<WriteCharacteristic>();

    memcpy(w->uuid.value, uuid.data(), uuid.size());

    w->cb = cb;

    w->gatt_chr.arg = static_cast<void*>(w.get());
    w->gatt_chr.uuid = reinterpret_cast<const ble_uuid_t*>(&w->uuid);
    w->gatt_chr.flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP;
    w->gatt_chr.access_cb = [](uint16_t conn_handle,
                               uint16_t attr_handle,
                               struct ble_gatt_access_ctxt* ctxt,
                               void* arg) {
        auto p = reinterpret_cast<WriteCharacteristic*>(arg);

        auto data_size = OS_MBUF_PKTLEN(ctxt->om);
        auto flattened = std::make_unique<uint8_t[]>(data_size);
        uint16_t out_sz = 0;
        auto rv = ble_hs_mbuf_to_flat(ctxt->om, flattened.get(), data_size, &out_sz);

        if (rv == 0)
        {
            auto payload_span = std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(flattened.get()), static_cast<size_t>(out_sz));
            p->cb(payload_span);
        }
        ble_gatts_chr_updated(attr_handle);

        return 0;
    };

    m_characteristics.push_back(std::move(w));
}

void
BleServerEsp32::AddNotifyGattCharacteristics(hal::Uuid128Span uuid)
{
    auto n = std::make_unique<WriteCharacteristic>();

    memcpy(n->uuid.value, uuid.data(), uuid.size());

    n->gatt_chr.arg = static_cast<void*>(n.get());
    n->gatt_chr.uuid = reinterpret_cast<const ble_uuid_t*>(&n->uuid);
    n->gatt_chr.flags = BLE_GATT_CHR_F_NOTIFY;
    n->gatt_chr.val_handle = &n->val_handle;
    // Nothing to read or write, but NimBLE requires an access callback
    n->gatt_chr.access_cb = [](uint16_t conn_handle,
                               uint16_t attr_handle,
                               struct ble_gatt_access_ctxt* ctxt,
                               void* arg) { return 0; };

    m_notify_characteristics.push_back(std::move(n));
}

bool
BleServerEsp32::Notify(hal::Uuid128Span uuid, std::span<const uint8_t> data)
{
    if (m_server_conn_handle == BLE_HS_CONN_HANDLE_NONE)
    {
        return false;
    }

    auto it = std::ranges::find_if(m_notify_characteristics, [uuid](const auto& n) {
        return std::equal(uuid.begin(), uuid.end(), std::begin(n->uuid.value));
    });
    if (it == m_notify_characteristics.end() || (*it)->val_handle == 0)
    {
        return false;
    }

    // ATT notifications carry MTU - 3 bytes of payload
    const size_t mtu = ble_att_mtu(m_server_conn_handle);
    const size_t chunk_size = mtu > 3 ? mtu - 3 : BLE_ATT_MTU_DFLT - 3;

    while (!data.empty())
    {
        auto chunk = data.first(std::min(chunk_size, data.size()));
        auto om = ble_hs_mbuf_from_flat(chunk.data(), chunk.size());
        if (om == nullptr)
        {
            MODLOG_DFLT(ERROR, "Notify: out of mbufs\n");
            return false;
        }

        // Consumes om, also on failure
        auto rc = ble_gatts_notify_custom(m_server_conn_handle, (*it)->val_handle, om);
        if (rc != 0)
        {
            MODLOG_DFLT(ERROR, "Notify failed; rc=%d\n", rc);
            return false;
        }

        data = data.subspan(chunk.size());
    }

    return true;
}


void
BleServerEsp32::ScanForService(hal::Uuid128Span service_uuid,
                               const ScanFilter& filter,
                               const std::function<void(std::unique_ptr<IPeer>)>& cb)
{
    m_peer_service_uuid = hal::Uuid128 {};
    std::copy(service_uuid.begin(), service_uuid.end(), m_peer_service_uuid->begin());
    m_peer_scan_filter = filter;
    m_peer_found_cb = cb;
    m_peer_matched_requested_service = false;

    StartScanForCurrentServiceFilter();
}

void
BleServerEsp32::StartScanForCurrentServiceFilter()
{
    if (!m_peer_service_uuid)
    {
        return;
    }

    uint8_t own_addr_type;
    struct ble_gap_disc_params disc_params = {};
    int rc;

    /* Figure out address to use while advertising (no privacy for now) */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0)
    {
        MODLOG_DFLT(ERROR, "error determining address type; rc=%d\n", rc);
        return;
    }

    /* Tell the controller to filter duplicates; we don't want to process
     * repeated advertisements from the same device.
     */
    disc_params.filter_duplicates = 1;

    /**
     * Perform an active scan, i.e., send scan requests to each advertiser. Some devices (e.g., the
     * BMS) only have the service UUID in the scan response.
     */
    disc_params.passive = 0;

    /* Use defaults for the rest of the parameters. */
    disc_params.itvl = 0;
    disc_params.window = 0;
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    /* Start discovery for 120 seconds */
    rc = ble_gap_disc(
        own_addr_type,
        (120 * 1000),
        &disc_params,
        [](struct ble_gap_event* event, void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->BleGapEvent(event);
        },
        this);
    if (rc != 0)
    {
        MODLOG_DFLT(ERROR, "Error initiating GAP discovery procedure; rc=%d\n", rc);
    }
}


void
BleServerEsp32::Start(IEventNotifier& notifier)
{
    // Setup the characteristics
    for (const auto& c : m_characteristics)
    {
        m_ble_gatt_chr_defs.push_back(c->gatt_chr);
    }
    for (const auto& c : m_notify_characteristics)
    {
        m_ble_gatt_chr_defs.push_back(c->gatt_chr);
    }
    // Terminator
    m_ble_gatt_chr_defs.push_back({0});

    m_gatt_svc_def.push_back({0});
    m_gatt_svc_def.back().type = BLE_GATT_SVC_TYPE_PRIMARY;
    m_gatt_svc_def.back().uuid = reinterpret_cast<const ble_uuid_t*>(&m_service_uuid);
    m_gatt_svc_def.back().includes = nullptr;
    m_gatt_svc_def.back().characteristics = m_ble_gatt_chr_defs.data();
    m_gatt_svc_def.push_back({0});

    nvs_flash_init(); // 1 - Initialize NVS flash using
    //esp_nimble_init();
    //esp_nimble_hci_init();                     // 2 - Initialize ESP controller
    nimble_port_init();  // 3 - Initialize the host stack

    // Events posted before this are handled by the first PollEvents
    if (kEventDriven)
    {
        m_event_driven = InstallEventqHook(notifier);
        if (!m_event_driven)
        {
            printf("BLE: can't hook the NimBLE event queue, polling instead\n");
        }
    }

    ble_svc_gap_init();  // 4 - Initialize NimBLE configuration - gap service
    ble_svc_gatt_init(); // 4 - Initialize NimBLE configuration - gatt service
    ble_svc_ans_init();

    // Gadgetbridge (i.e., the phone) might bond, and then expects encryption to work on
    // reconnects. So keep the keys (in NVS with CONFIG_BT_NIMBLE_NVS_PERSIST).
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();

    uint8_t ble_mac[6] = {};
    // Gadgetbridge recognizes the device as a Bangle.js from the name prefix
    std::string device_name = "Bangle.js radbuzz";
    if (esp_read_mac(ble_mac, ESP_MAC_BT) == ESP_OK)
    {
        device_name = fmt::format("Bangle.js radbuzz_{:02x}{:02x}", ble_mac[1], ble_mac[0]);
    }
    ble_svc_gap_device_name_set(device_name.c_str());

    ble_gatts_count_cfg(
        m_gatt_svc_def.data()); // 4 - Initialize NimBLE configuration - config gatt services
    ble_gatts_add_svcs(
        m_gatt_svc_def.data()); // 4 - Initialize NimBLE configuration - queues gatt services.

    ble_gap_write_sugg_def_data_len(0xfb, 0x1000);

    ble_hs_cfg.sync_cb = []() // 5 - Initialize application
    {
        ble_hs_id_infer_auto(
            0, &g_server->m_ble_addr_type); // Determines the best address type automatically
        g_server->AppAdvertise();           // Define the BLE connection
    };
}

void
BleServerEsp32::SetEnabled(bool enabled)
{
    if (enabled == m_enabled)
    {
        return;
    }

    m_enabled = enabled;
    printf("BLE: %s\n", enabled ? "Enabled" : "Disabled");
    // Not started yet, then advertises on sync if enabled
    if (!ble_hs_synced())
    {
        return;
    }

    if (enabled)
    {
        if (m_server_conn_handle == BLE_HS_CONN_HANDLE_NONE && !ble_gap_adv_active())
        {
            AppAdvertise();
        }
        return;
    }

    if (ble_gap_adv_active())
    {
        ble_gap_adv_stop();
    }
    if (m_server_conn_handle != BLE_HS_CONN_HANDLE_NONE)
    {
        // Reported to the listener on the disconnect event
        ble_gap_terminate(m_server_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void
BleServerEsp32::AppAdvertise()
{
    if (!m_enabled)
    {
        return;
    }

    // GAP - device name definition
    struct ble_hs_adv_fields fields;
    const char* device_name;

    memset(&fields, 0, sizeof(fields));
    device_name = ble_svc_gap_device_name(); // Read the BLE device name
    fields.name = (uint8_t*)device_name;
    fields.name_len = strlen(device_name);
    fields.name_is_complete = 1;
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    ble_gap_adv_set_fields(&fields);

    // GAP - device connectivity definition
    struct ble_gap_adv_params adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND; // connectable or non-connectable
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN; // discoverable or non-discoverable

    ble_gap_adv_start(
        m_ble_addr_type,
        NULL,
        BLE_HS_FOREVER,
        &adv_params,
        [](struct ble_gap_event* event, void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->BleGapEvent(event);
        },
        static_cast<void*>(this));
}

bool
BleServerEsp32::ConnectIfPeerMatches(const struct ble_gap_disc_desc* disc)
{
    if (!m_peer_service_uuid)
    {
        return false;
    }

    /* The device has to be advertising connectability, or respond to the (active) scan. */
    if (disc->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND &&
        disc->event_type != BLE_HCI_ADV_RPT_EVTYPE_DIR_IND &&
        disc->event_type != BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP)
    {
        return false;
    }

    struct ble_hs_adv_fields fields;
    auto rc = ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data);
    if (rc != 0)
    {
        return false;
    }

    // The service, or the filter (the service is verified via GATT after connecting)
    auto uuid_matches = [this](const hal::Uuid128& uuid) {
        return UuidEquals(*m_peer_service_uuid, uuid) ||
               (m_peer_scan_filter.advertised_uuid &&
                UuidEquals(*m_peer_scan_filter.advertised_uuid, uuid));
    };

    auto matches = false;
    for (auto i = 0; i < fields.num_uuids16; i++)
    {
        matches |= uuid_matches(UuidFromBle(fields.uuids16[i].u));
    }
    for (auto i = 0; i < fields.num_uuids32; i++)
    {
        matches |= uuid_matches(UuidFromBle(fields.uuids32[i].u));
    }
    for (auto i = 0; i < fields.num_uuids128; i++)
    {
        matches |= uuid_matches(UuidFromBle(fields.uuids128[i].u));
    }

    if (const auto& prefix = m_peer_scan_filter.name_prefix; !prefix.empty() && fields.name)
    {
        const auto name =
            std::string_view(reinterpret_cast<const char*>(fields.name), fields.name_len);
        matches |= name.starts_with(prefix);
    }

    if (!matches)
    {
        return false;
    }

    // Advertising addresses are stored in little-endian byte order in NimBLE
    printf("Found peer '%.*s', MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
           fields.name ? fields.name_len : 0,
           fields.name ? reinterpret_cast<const char*>(fields.name) : "",
           disc->addr.val[5],
           disc->addr.val[4],
           disc->addr.val[3],
           disc->addr.val[2],
           disc->addr.val[1],
           disc->addr.val[0]);

    return true;
}

int
BleServerEsp32::PeerSvcDisced(uint16_t conn_handle,
                              const struct ble_gatt_error* error,
                              const struct ble_gatt_svc* service)
{
    int rc = -1;

    switch (error->status)
    {
    case 0: {
        auto discovered_uuid = UuidFromBle(service->uuid.u);
        printf("Discovered service start=%u end=%u ", service->start_handle, service->end_handle);
        PrintUuid(discovered_uuid);

        if (m_peer_service_uuid && UuidEquals(*m_peer_service_uuid, discovered_uuid))
        {
            printf("Matched requested service UUID: ");
            PrintUuid(*m_peer_service_uuid);
            m_peer_svc_start_handle = service->start_handle;
            m_peer_svc_end_handle = service->end_handle;
        }
    }
        rc = 0;
        break;

    case BLE_HS_EDONE:
        printf("Service discovery done\n");
        if (m_peer_svc_start_handle != 0 && m_peer_svc_end_handle != 0)
        {
            m_peer_matched_requested_service = true;
            rc = StartPeerChrDiscovery(conn_handle);
        }
        else
        {
            printf("Requested service not found on peer; disconnecting and continuing scan\n");
            ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            rc = 0;
        }
        /* All descriptors in this characteristic discovered; start discovering
         * descriptors in the next characteristic.
         */
        //        if (peer->disc_prev_chr_val > 0) {
        //            peer_disc_dscs(peer);
        //        }
        break;

    default:
        /* Error; abort discovery. */
        rc = error->status;
        break;
    }

    if (rc != 0)
    {
        /* Error; abort discovery. */
        //        peer_disc_complete(peer, rc);
    }

    return rc;
}

int
BleServerEsp32::PeerChrDisced(uint16_t conn_handle,
                              const struct ble_gatt_error* error,
                              const struct ble_gatt_chr* chr)
{
    int rc = -1;

    switch (error->status)
    {
    case 0: {
        auto uuid = UuidFromBle(chr->uuid.u);
        const bool prefer_this_char =
            UuidEquals(uuid, kPreferredPeerCharacteristicUuid) || m_peer_chr_val_handle == 0;
        if (prefer_this_char)
        {
            m_peer_char_uuid = uuid;
            m_peer_chr_val_handle = chr->val_handle;
        }
    }
        rc = 0;
        break;

    case BLE_HS_EDONE:
        printf("Characteristic discovery done\n");
        if (m_peer_chr_val_handle != 0)
        {
            // Finalize after descriptor discovery so CCCD is available before
            // clients attempt subscription and first command write.
            rc = StartPeerDscDiscovery(conn_handle);
        }
        else
        {
            rc = 0;
        }
        break;

    default:
        rc = error->status;
        break;
    }

    return rc;
}

int
BleServerEsp32::PeerDscDisced(uint16_t conn_handle,
                              const struct ble_gatt_error* error,
                              uint16_t chr_val_handle,
                              const struct ble_gatt_dsc* dsc)
{
    int rc = -1;

    switch (error->status)
    {
    case 0: {
        auto dsc_uuid = ble_uuid_u16(&dsc->uuid.u);
        if (dsc_uuid == BLE_GATT_DSC_CLT_CFG_UUID16)
        {
            m_peer_cccd_handle = dsc->handle;
            m_value_to_cccd_handle[chr_val_handle] = dsc->handle;
            if (m_pending_notification_subscriptions.find(chr_val_handle) !=
                m_pending_notification_subscriptions.end())
            {
                auto enabled = EnablePeerNotifications(conn_handle, dsc->handle);
                printf("Deferred subscribe on handle %u %s\n",
                       chr_val_handle,
                       enabled ? "enabled" : "failed");
                if (enabled)
                {
                    m_pending_notification_subscriptions.erase(chr_val_handle);
                }
            }
            rc = 0;
        }
        else
        {
            rc = 0;
        }
        break;
    }

    case BLE_HS_EDONE:
        printf("Descriptor discovery done\n");
        FinalizePeerDiscovery(conn_handle);
        rc = 0;
        break;

    default:
        // Some peers return an ATT error when no descriptor entries exist in
        // the requested range. We already have a usable characteristic.
        printf("Descriptor discovery returned rc=%d; continuing without descriptors\n",
               error->status);
        FinalizePeerDiscovery(conn_handle);
        rc = 0;
        break;
    }

    return rc;
}

int
BleServerEsp32::PeerWriteComplete(uint16_t conn_handle,
                                  const struct ble_gatt_error* error,
                                  struct ble_gatt_attr* attr)
{
    if (error->status == 0)
    {
        return 0;
    }

    MODLOG_DFLT(ERROR, "Write failed; rc=%d\n", error->status);
    return error->status;
}

int
BleServerEsp32::PeerReadComplete(uint16_t conn_handle,
                                 const struct ble_gatt_error* error,
                                 struct ble_gatt_attr* attr)
{
    if (error->status != 0)
    {
        MODLOG_DFLT(ERROR, "Read failed; rc=%d\n", error->status);
        return error->status;
    }

    if (attr == nullptr)
    {
        return 0;
    }

    auto cb_it = m_read_callbacks.find(attr->handle);
    if (cb_it == m_read_callbacks.end())
    {
        return 0;
    }

    auto data_size = OS_MBUF_PKTLEN(attr->om);
    auto flattened = std::make_unique<uint8_t[]>(data_size);
    uint16_t out_sz = 0;
    auto rv = ble_hs_mbuf_to_flat(attr->om, flattened.get(), data_size, &out_sz);

    if (rv == 0)
    {
        auto payload_span = std::span<const uint8_t>(flattened.get(), static_cast<size_t>(out_sz));
        cb_it->second(payload_span);
    }

    m_read_callbacks.erase(cb_it);
    return 0;
}

void
BleServerEsp32::FinalizePeerDiscovery(uint16_t conn_handle)
{
    if (m_peer_reported_to_client)
    {
        printf("Peer already reported to client; skipping\n");
        return;
    }

    if (!m_peer_service_uuid || !m_peer_char_uuid || m_peer_chr_val_handle == 0)
    {
        printf("Other; %d %d %d\n",
               m_peer_service_uuid.has_value(),
               m_peer_char_uuid.has_value(),
               m_peer_chr_val_handle);
        return;
    }

    std::vector<std::unique_ptr<Characteristic>> characteristics;
    characteristics.push_back(std::make_unique<Characteristic>(
        *this, conn_handle, *m_peer_char_uuid, m_peer_chr_val_handle, m_peer_cccd_handle));

    auto service = std::make_unique<Service>(*m_peer_service_uuid, std::move(characteristics));
    m_peer_found_cb(std::make_unique<Peer>(conn_handle, *this, std::move(service)));
    m_peer_reported_to_client = true;
}

int
BleServerEsp32::StartPeerSvcDiscovery(uint16_t conn_handle)
{
    m_peer_svc_start_handle = 0;
    m_peer_svc_end_handle = 0;
    m_peer_char_uuid.reset();
    m_peer_chr_val_handle = 0;
    m_peer_cccd_handle = 0;
    m_peer_reported_to_client = false;
    m_value_to_cccd_handle.clear();
    m_pending_notification_subscriptions.clear();

    // Enumerate all services and compare in callback. This is robust for both
    // 16-bit SIG UUID services and full 128-bit vendor UUID services.
    return ble_gattc_disc_all_svcs(
        conn_handle,
        [](uint16_t ch,
           const struct ble_gatt_error* error,
           const struct ble_gatt_svc* service,
           void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerSvcDisced(ch, error, service);
        },
        this);
}

int
BleServerEsp32::StartPeerChrDiscovery(uint16_t conn_handle)
{
    if (m_peer_svc_start_handle == 0 || m_peer_svc_end_handle == 0)
    {
        return 0;
    }

    return ble_gattc_disc_all_chrs(
        conn_handle,
        m_peer_svc_start_handle,
        m_peer_svc_end_handle,
        [](uint16_t ch,
           const struct ble_gatt_error* error,
           const struct ble_gatt_chr* chr,
           void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerChrDisced(ch, error, chr);
        },
        this);
}

int
BleServerEsp32::StartPeerDscDiscovery(uint16_t conn_handle)
{
    if (m_peer_chr_val_handle == 0 || m_peer_svc_end_handle == 0)
    {
        FinalizePeerDiscovery(conn_handle);
        return 0;
    }

    if (m_peer_chr_val_handle >= m_peer_svc_end_handle)
    {
        FinalizePeerDiscovery(conn_handle);
        return 0;
    }

    // NimBLE expects the characteristic value handle here and scans descriptors
    // in the range (chr_val_handle, end_handle]. Passing +1 can skip CCCD.
    return ble_gattc_disc_all_dscs(
        conn_handle,
        m_peer_chr_val_handle,
        m_peer_svc_end_handle,
        [](uint16_t ch,
           const struct ble_gatt_error* error,
           uint16_t chr_val_handle,
           const struct ble_gatt_dsc* dsc,
           void* arg) {
            auto p = reinterpret_cast<BleServerEsp32*>(arg);
            return p->PeerDscDisced(ch, error, chr_val_handle, dsc);
        },
        this);
}

int
BleServerEsp32::BleGapEvent(struct ble_gap_event* event)
{
    switch (event->type)
    {
    // Advertise if connected
    case BLE_GAP_EVENT_DISC:
        if (m_peer_service_uuid && ConnectIfPeerMatches(&event->disc))
        {
            // Stop scanning
            auto rc = ble_gap_disc_cancel();
            if (rc != 0)
            {
                MODLOG_DFLT(DEBUG, "Failed to cancel scan; rc=%d\n", rc);
                break;
            }

            /* Figure out address to use for connect (no privacy for now) */
            uint8_t own_addr_type;
            rc = ble_hs_id_infer_auto(0, &own_addr_type);
            if (rc != 0)
            {
                MODLOG_DFLT(ERROR, "error determining address type; rc=%d\n", rc);
                break;
            }

            // Try to connect the the advertiser.
            auto addr = &((struct ble_gap_disc_desc*)&event->disc)->addr;
            m_peer_connect_in_progress = true;
            rc = ble_gap_connect(
                own_addr_type,
                addr,
                30000,
                NULL,
                [](struct ble_gap_event* event, void* arg) {
                    auto p = reinterpret_cast<BleServerEsp32*>(arg);
                    return p->BleGapEvent(event);
                },
                this);
            if (rc != 0)
            {
                m_peer_connect_in_progress = false;
                MODLOG_DFLT(ERROR, "Failed to connect to device \n");
                break;
            }
        }
        break;

    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI("GAP", "BLE GAP EVENT CONNECT %s", event->connect.status == 0 ? "OK!" : "FAILED!");
        if (event->connect.status != 0)
        {
            if (m_peer_connect_in_progress)
            {
                m_peer_connect_in_progress = false;
                if (m_peer_service_uuid)
                {
                    StartScanForCurrentServiceFilter();
                }
            }
            //            AppAdvertise();
        }

        if (event->connect.status == 0)
        {
            if (!m_peer_connect_in_progress)
            {
                // Reported as connected on subscribe, when the phone can receive notifications
                m_server_conn_handle = event->connect.conn_handle;
                if (!m_enabled)
                {
                    // Connected while advertising was being stopped
                    ble_gap_terminate(m_server_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                }
                break;
            }

            m_peer_connect_in_progress = false;
            m_peer_conn_handle = event->connect.conn_handle;
            m_notification_callbacks.clear();
            auto rc = StartPeerSvcDiscovery(event->connect.conn_handle);
            if (rc != 0)
            {
                MODLOG_DFLT(ERROR, "Failed to start peer service discovery; rc=%d\n", rc);
                return rc;
            }
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT: {
        ESP_LOGI("GAP", "BLE GAP EVENT DISCONNECT %d", event->disconnect.reason);
        if (event->disconnect.conn.conn_handle == m_server_conn_handle)
        {
            m_server_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            if (m_server_subscribed)
            {
                m_server_subscribed = false;
                m_on_connection_changed(false);
            }
            AppAdvertise();
            break;
        }

        if (event->disconnect.conn.conn_handle != m_peer_conn_handle)
        {
            printf("Ignoring non-peer disconnect on handle %u\n",
                   event->disconnect.conn.conn_handle);
            AppAdvertise();
            break;
        }

        m_peer_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        m_peer_svc_start_handle = 0;
        m_peer_svc_end_handle = 0;
        m_peer_char_uuid.reset();
        m_peer_chr_val_handle = 0;
        m_peer_cccd_handle = 0;
        m_peer_connect_in_progress = false;
        m_notification_callbacks.clear();

        const bool matched_service = m_peer_matched_requested_service;
        if (matched_service)
        {
            m_peer_service_uuid.reset();
        }

        m_peer_matched_requested_service = false;
        AppAdvertise();

        if (!matched_service && m_peer_service_uuid)
        {
            StartScanForCurrentServiceFilter();
        }
    }
    break;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        auto data_size = OS_MBUF_PKTLEN(event->notify_rx.om);
        auto flattened = std::make_unique<uint8_t[]>(data_size);
        uint16_t out_sz = 0;
        auto rv = ble_hs_mbuf_to_flat(event->notify_rx.om, flattened.get(), data_size, &out_sz);
        if (rv == 0)
        {
            auto handle = event->notify_rx.attr_handle;
            auto cb_it = m_notification_callbacks.find(handle);
            if (cb_it != m_notification_callbacks.end())
            {
                auto payload_span = std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(flattened.get()), static_cast<size_t>(out_sz));
                cb_it->second(payload_span);
            }
            else
            {
                printf("Notify (%u bytes) on unhandled handle %u: ", out_sz, handle);
                for (uint16_t i = 0; i < out_sz; ++i)
                {
                    printf("%02x", flattened[i]);
                }
                printf("\n");
            }
        }
        break;
    }
    case BLE_GAP_EVENT_DATA_LEN_CHG:
        break;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI("GAP", "MTU on handle %u: %u", event->mtu.conn_handle, event->mtu.value);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI("GAP",
                 "Subscribe on handle %u, attr %u: notify %d->%d, reason %d",
                 event->subscribe.conn_handle,
                 event->subscribe.attr_handle,
                 event->subscribe.prev_notify,
                 event->subscribe.cur_notify,
                 event->subscribe.reason);
        if (event->subscribe.conn_handle == m_server_conn_handle &&
            std::ranges::any_of(m_notify_characteristics,
                                [handle = event->subscribe.attr_handle](const auto& n) {
                                    return n->val_handle == handle;
                                }))
        {
            // Also on unsubscribe, which NimBLE reports (reason TERM) before the disconnect
            const bool subscribed = event->subscribe.cur_notify != 0;
            if (subscribed != m_server_subscribed)
            {
                m_server_subscribed = subscribed;
                m_on_connection_changed(subscribed);
            }
        }
        break;
    case BLE_GAP_EVENT_CONN_UPDATE:
        ESP_LOGI("GAP",
                 "Connection update on handle %u, status %d",
                 event->conn_update.conn_handle,
                 event->conn_update.status);
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI("GAP",
                 "Encryption change on handle %u, status %d",
                 event->enc_change.conn_handle,
                 event->enc_change.status);
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // The peer has lost its keys (e.g., unpaired on the phone). Forget ours and pair again
        ESP_LOGI("GAP", "Repeat pairing on handle %u", event->repeat_pairing.conn_handle);

        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
        {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
    case BLE_GAP_EVENT_LINK_ESTAB:
        break;
    case BLE_GAP_EVENT_NOTIFY_TX:
        if (event->notify_tx.status != 0 && event->notify_tx.status != BLE_HS_EDONE)
        {
            ESP_LOGI("GAP", "Notify TX failed, status %d", event->notify_tx.status);
        }
        break;

    // Advertise again after completion of the event
    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI("GAP", "BLE GAP EVENT");
        AppAdvertise();
        break;
    default:
        ESP_LOGI("GAP", "Unhandled GAP event %d", event->type);
        break;
    }

    return 0;
}

std::optional<milliseconds>
BleServerEsp32::PollEvents()
{
    // From https://github.com/espressif/esp-idf/issues/3555#issuecomment-497148594
    auto eventq = nimble_port_get_dflt_eventq();

    struct ble_npl_event* ev;
    do
    {
        ev = ble_npl_eventq_get(eventq, 0);

        if (ev != nullptr)
        {
            ble_npl_event_run(ev);
        }
    } while (ev);

    // The NimBLE host runs here, on the caller's thread, so it's polled unless the event queue
    // hook notifies
    if (m_event_driven)
    {
        return std::nullopt;
    }
    return kPollInterval;
}
