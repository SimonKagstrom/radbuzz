#include "king_shark_bms.hh"

KingSharkBms::KingSharkBms(ApplicationState& state, hal::IBleClient& ble_client)
    : m_state(state)
    , m_ble_client(ble_client)
{
    auto ps = m_state.CheckoutPartialSnapshot<AS::bms_data>();

    ps.GetWritableReference<AS::bms_data>().valid = false;
}

void
KingSharkBms::OnStartup()
{
    // Give the BLE stack, started by the BleConnection, time to come up
    m_startup_timer = StartTimer(1s, [this]() {
        StartScan();
        return std::nullopt;
    });
}

void
KingSharkBms::StartScan()
{
    // The BMS doesn't advertise the ffe0 service, but these instead
    const hal::IBleClient::ScanFilter filter {
        .advertised_uuid = hal::detail::StringToUuid128("000061c9-0000-1000-8000-00805f9b34fb"),
        .name_prefix = "A&BT-",
    };

    // The callbacks run in the context of the BLE server, so the work is done in OnActivation
    m_ble_client.ScanForService(
        hal::detail::StringToUuid128("0000ffe0-0000-1000-8000-00805f9b34fb"),
        filter,
        [this](auto peer) {
            m_battery_peer = std::move(peer);
            if (!m_battery_peer)
            {
                return;
            }

            auto services = m_battery_peer->GetServices();
            if (services.empty())
            {
                printf("Connected peer has no services\n");
                return;
            }

            auto characteristics = services.front()->GetCharacteristics();
            if (characteristics.empty())
            {
                printf("Connected service has no characteristics\n");
                return;
            }

            constexpr auto kFfe1Uuid =
                hal::detail::StringToUuid128("0000ffe1-0000-1000-8000-00805f9b34fb");
            for (auto* characteristic : characteristics)
            {
                auto uuid = characteristic->GetUuid();

                if (uuid == kFfe1Uuid)
                {
                    m_battery_cmd_char = characteristic;
                    break;
                }
            }
            if (m_battery_cmd_char == nullptr)
            {
                printf("FFE1 characteristic not found on connected peer\n");
                return;
            }
            auto subscribe_ok = m_battery_cmd_char->Subscribe([this](std::span<const uint8_t> data) {
                m_packet_protocol.PushData(data);
                Awake();
            });
            if (!subscribe_ok)
            {
                printf("Subscribe on FFE1 failed\n");
            }

            // Start polling
            Awake();
        });
}

std::optional<milliseconds>
KingSharkBms::OnActivation()
{
    if (m_battery_cmd_char && m_poll_timer == nullptr)
    {
        m_poll_timer = StartTimer(100ms, [this]() {
            auto command = m_packet_protocol.BuildTxPacket(0x16, std::array<uint8_t, 1> {0x00});

            if (command)
            {
                m_battery_cmd_char->Write(*command);
            }

            return 5s;
        });
    }

    while (auto packet = m_packet_protocol.Poll())
    {
        if (m_state.Get<AS::demo_mode>())
        {
            // Make sure it's not disabling the bms data while the demo is running
            m_invalidate_timer = nullptr;
            continue;
        }

        HandlePacket(*packet);
    }

    return std::nullopt;
}

void
KingSharkBms::HandlePacket(std::span<const uint8_t> p)
{
    for (auto b : p)
    {
        printf("%02x", b);
    }
    printf("\n");

    /*
     * This is the reply to an information packet. See king_shark_bms_protocol.md for
     * more info about the protocol.
     *
     * TODO: Fix this ugly hack
     */
    // Reply to an information packet (0x16). TODO: Fix this ugly crudeness
    if (p.size() >= 0x29 && p[0] == 0x16)
    {
        auto ps = m_state.CheckoutPartialSnapshot<AS::bms_data, AS::battery::soc>();
        auto& bms_data = ps.GetWritableReference<AS::bms_data>();

        bms_data.valid = true;
        bms_data.soc = p[4];
        bms_data.highest_cell_temp = p[6];
        bms_data.bms_temperature = p[8]; // Other temperature

        // We now control the SoC
        ps.Set<AS::battery::soc>(bms_data.soc);

        // Invalidate if there are no more replies from the BMS
        m_invalidate_timer = StartTimer(10s, [this]() {
            m_state.CheckoutPartialSnapshot<AS::bms_data>()
                .GetWritableReference<AS::bms_data>()
                .valid = false;

            printf("BMS data invalidated due to timeout\n");
            return std::nullopt;
        });
    }
}
