#include "job_pool_thread.hh"
#include "king_shark_bms.hh"
#include "test.hh"
#include "thread_fixture.hh"

#include <vector>

namespace
{

constexpr auto kFfe1Uuid = hal::detail::StringToUuid128("0000ffe1-0000-1000-8000-00805f9b34fb");

class CharacteristicStub : public hal::IBleClient::ICharacteristic
{
public:
    explicit CharacteristicStub(hal::Uuid128 characteristic_uuid)
        : uuid(characteristic_uuid)
    {
    }

    hal::Uuid128 GetUuid() const final
    {
        return uuid;
    }

    bool Write(std::span<const uint8_t> data) final
    {
        writes.emplace_back(data.begin(), data.end());
        return true;
    }

    bool Read(DataCallback cb) final
    {
        return false;
    }

    bool Subscribe(DataCallback cb) final
    {
        on_data = std::move(cb);
        return subscribe_ok;
    }

    void Unsubscribe() final
    {
    }

    hal::Uuid128 uuid;
    std::vector<std::vector<uint8_t>> writes;
    DataCallback on_data;
    bool subscribe_ok {true};
};

class ServiceStub : public hal::IBleClient::IService
{
public:
    hal::Uuid128 GetUuid() const final
    {
        return hal::detail::StringToUuid128("0000ffe0-0000-1000-8000-00805f9b34fb");
    }

    std::vector<hal::IBleClient::ICharacteristic*> GetCharacteristics() final
    {
        return characteristics;
    }

    std::vector<hal::IBleClient::ICharacteristic*> characteristics;
};

class PeerStub : public hal::IBleClient::IPeer
{
public:
    explicit PeerStub(std::vector<hal::IBleClient::IService*> peer_services)
        : services(std::move(peer_services))
    {
    }

    bool IsConnected() const final
    {
        return true;
    }

    void Disconnect() final
    {
    }

    std::vector<hal::IBleClient::IService*> GetServices() final
    {
        return services;
    }

    std::vector<hal::IBleClient::IService*> services;
};

class ClientStub : public hal::IBleClient
{
public:
    void ScanForService(hal::Uuid128Span service_uuid,
                        const ScanFilter& filter,
                        const std::function<void(std::unique_ptr<IPeer>)>& cb) final
    {
        scans++;
        on_found = cb;
    }

    unsigned scans {0};
    std::function<void(std::unique_ptr<IPeer>)> on_found;
};

class Fixture : public ThreadFixture
{
public:
    Fixture()
    {
        service.characteristics = {&characteristic};

        ble_pool.AttachPooledThread(std::make_unique<KingSharkBms>(state, client));
        SetThread(&ble_pool);
        ble_pool.Start("ble");
        RunLoopWhileReady();
    }

    // Past the startup delay
    void StartScan()
    {
        AdvanceTimeAndRunLoop(1s);
        REQUIRE(client.scans == 1);
    }

    void FindBms(std::vector<hal::IBleClient::IService*> services)
    {
        client.on_found(std::make_unique<PeerStub>(std::move(services)));
        RunLoopWhileReady();
    }

    // Received in 20 byte chunks, like from the BMS
    void Receive(std::span<const uint8_t> data)
    {
        REQUIRE(characteristic.on_data);
        for (auto offset = 0uz; offset < data.size(); offset += 20)
        {
            characteristic.on_data(data.subspan(offset, std::min(20uz, data.size() - offset)));
        }
        RunLoopWhileReady();
    }

    // An information reply from the BMS, see king_shark_bms_protocol.md
    std::vector<uint8_t> InformationReply()
    {
        constexpr auto kPayload = std::array<uint8_t, 0x2a> {
            0x02, 0x61, 0x23, 0x64, 0x13, 0x11, 0x15, 0x17, 0x01, 0x00, 0x8E, 0x2B, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0xC5, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x21, 0x0E, 0x1F, 0x0E, 0x01, 0x06, 0x53, 0x31, 0x39, 0x32};

        // The packet points into the protocol
        KingSharkPacketProtocol protocol;
        auto packet = protocol.BuildTxPacket(0x16, kPayload);
        REQUIRE(packet);

        return {packet->begin(), packet->end()};
    }

    std::vector<uint8_t> InformationRequest()
    {
        KingSharkPacketProtocol protocol;
        auto packet = protocol.BuildTxPacket(0x16, std::array<uint8_t, 1> {0x00});
        REQUIRE(packet);

        return {packet->begin(), packet->end()};
    }

    ClientStub client;
    CharacteristicStub characteristic {kFfe1Uuid};
    ServiceStub service;
    ApplicationState state;

    JobPoolThread ble_pool;
};

} // namespace

TEST_SUITE_BEGIN("king_shark_bms");

TEST_CASE_FIXTURE(Fixture, "the King Shark BMS is scanned for after a startup delay")
{
    CHECK(state.Get<AS::bms_data>()->valid == false);

    AdvanceTimeAndRunLoop(999ms);
    CHECK(client.scans == 0);

    AdvanceTimeAndRunLoop(1ms);
    CHECK(client.scans == 1);
}

TEST_CASE_FIXTURE(Fixture, "the King Shark BMS is polled for information")
{
    StartScan();

    WHEN("the BMS is found")
    {
        FindBms({&service});

        THEN("it's polled shortly after, and then periodically")
        {
            AdvanceTimeAndRunLoop(100ms);
            REQUIRE(characteristic.writes.size() == 1);
            CHECK(characteristic.writes[0] == InformationRequest());

            AdvanceTimeAndRunLoop(5s);
            CHECK(characteristic.writes.size() == 2);
        }

        AND_WHEN("it replies, in chunks")
        {
            Receive(InformationReply());

            THEN("the BMS data and state of charge are updated")
            {
                auto bms_data = state.Get<AS::bms_data>();
                CHECK(bms_data->valid == true);
                CHECK(bms_data->soc == 0x23);
                CHECK(bms_data->highest_cell_temp == 0x13);
                CHECK(bms_data->bms_temperature == 0x15);
                CHECK(state.Get<AS::battery::soc>() == 0x23);
            }

            AND_WHEN("it stops replying")
            {
                AdvanceTimeAndRunLoop(9s);
                REQUIRE(state.Get<AS::bms_data>()->valid == true);

                AdvanceTimeAndRunLoop(2s);

                THEN("the BMS data is invalidated")
                {
                    CHECK(state.Get<AS::bms_data>()->valid == false);
                }
            }
        }

        AND_WHEN("a reply arrives in demo mode")
        {
            state.Set<AS::demo_mode>(true);
            Receive(InformationReply());

            THEN("it's ignored, since the demo controls the state")
            {
                CHECK(state.Get<AS::bms_data>()->valid == false);
            }
        }

        AND_WHEN("broken data arrives")
        {
            auto reply = InformationReply();
            reply[10] ^= 0xff; // In the payload, so the checksum is wrong

            Receive(reply);
            Receive(std::array<uint8_t, 5> {0x01, 0x02, 0x03, 0x04, 0x05});

            THEN("it's ignored")
            {
                CHECK(state.Get<AS::bms_data>()->valid == false);
            }

            AND_WHEN("a valid reply follows")
            {
                Receive(InformationReply());

                THEN("it's handled")
                {
                    CHECK(state.Get<AS::bms_data>()->valid == true);
                }
            }
        }
    }

    WHEN("a peer without the FFE1 characteristic is found")
    {
        CharacteristicStub other {hal::detail::StringToUuid128("0000ffe2-0000-1000-8000-00805f9b34fb")};
        service.characteristics = {&other};
        FindBms({&service});

        THEN("it's not polled")
        {
            AdvanceTimeAndRunLoop(10s);
            CHECK(other.writes.empty());
            CHECK(characteristic.writes.empty());
        }
    }

    WHEN("a peer with a service without characteristics is found")
    {
        service.characteristics = {};
        FindBms({&service});

        THEN("it's not polled")
        {
            AdvanceTimeAndRunLoop(10s);
            CHECK(characteristic.writes.empty());
        }
    }

    WHEN("subscribing to the BMS replies fails")
    {
        characteristic.subscribe_ok = false;
        FindBms({&service});

        THEN("it's still polled, since a later subscription might work")
        {
            AdvanceTimeAndRunLoop(100ms);
            CHECK(characteristic.writes.size() == 1);
        }
    }

    WHEN("a peer without services is found")
    {
        FindBms({});

        THEN("it's not polled")
        {
            AdvanceTimeAndRunLoop(10s);
            CHECK(characteristic.writes.empty());
        }
    }

    WHEN("the scan fails")
    {
        client.on_found(nullptr);
        RunLoopWhileReady();

        THEN("nothing is polled")
        {
            AdvanceTimeAndRunLoop(10s);
            CHECK(characteristic.writes.empty());
        }
    }
}

TEST_SUITE_END();
