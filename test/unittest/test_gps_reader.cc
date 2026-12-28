#include "gps_reader.hh"
#include "hal/mock/mock_gps.hh"
#include "mock_event_notifier.hh"
#include "test.hh"
#include "thread_fixture.hh"


namespace
{

class Fixture : public ThreadFixture
{
public:
    Fixture()
    {
        state.Set<AS::configuration::recent_power_distance>(50);

        SetThread(&gps_reader);

        gps_reader.Start("gps_reader");
    }

    ApplicationState state;
    MockGps mock_gps;
    GpsReader gps_reader {state, mock_gps};

    // Some well-known positions
    const GpsPosition kStockholmWgs84 {59.3293, 18.0686};
    const Point stockholm {*Wgs84ToOsmPoint(kStockholmWgs84, kDefaultZoom)};

    const GpsPosition kBraxenWgs84 {59.513855291284244, 17.036614462012853};
    const Point braxen {*Wgs84ToOsmPoint(kBraxenWgs84, kDefaultZoom)};

    // Simulate the GPS delivering data: wake up the thread and hand over the data
    void DeliverData(const hal::RawGpsData& data)
    {
        if (m_gps_notifier)
        {
            m_gps_notifier->Notify();
        }

        REQUIRE_CALL(mock_gps, WaitForData(_)).LR_SIDE_EFFECT(m_gps_notifier = &_1).RETURN(data);
        REQUIRE(DoRunLoop());
    }

private:
    IEventNotifier* m_gps_notifier {nullptr};
};

} // namespace


TEST_SUITE_BEGIN("gps_reader");

TEST_CASE_FIXTURE(Fixture, "The GPS state is silent at start")
{
    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
}

TEST_CASE_FIXTURE(Fixture, "The position is at home until there is a fix")
{
    state.Set<AS::configuration::home_position>(braxen);
    GpsReader reader {state, mock_gps};

    // The conversion can end up on the pixel next to it
    const auto position = *state.Get<AS::pixel_position>();
    CHECK(std::abs(position.x - braxen.x) <= 1);
    CHECK(std::abs(position.y - braxen.y) <= 1);
    CHECK(position.zoom == kDefaultZoom);
    CHECK(state.Get<AS::gps::status>() == GpsStatus::kSilent);
}

TEST_CASE_FIXTURE(Fixture, "When started, the GPS reader will wait for data")
{
    REQUIRE_CALL(mock_gps, WaitForData(_)).RETURN(std::nullopt);
    DoRunLoop();
}

TEST_CASE_FIXTURE(Fixture, "When data is received, the GPS state switches to kNoFix")
{
    // Data, but not yet valid
    hal::RawGpsData raw_data {.position = std::nullopt, .heading = 1.0f, .speed = 2.0f};

    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
    MockEventNotifier notifier;
    auto c = state.AttachListener<AS::gps::status>(notifier);

    REQUIRE_CALL(notifier, Notify())
        .SIDE_EFFECT(CHECK(state.Get<AS::gps::status>() == GpsStatus::kNoFix));
    REQUIRE_CALL(mock_gps, WaitForData(_)).RETURN(raw_data);
    DoRunLoop();

    REQUIRE(*state.Get<AS::pixel_position>() == stockholm);
}

TEST_CASE_FIXTURE(Fixture, "When data dries up, the GPS state switches to kSilent after a timeout")
{
    // Data, but not yet valid
    hal::RawGpsData raw_data {.position = std::nullopt, .heading = 1.0f, .speed = 2.0f};
    REQUIRE_CALL(mock_gps, WaitForData(_)).RETURN(raw_data);
    DoRunLoop();
    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kNoFix);

    WHEN("5 seconds without GPS input has passed")
    {
        ALLOW_CALL(mock_gps, WaitForData(_)).RETURN(std::nullopt);
        AdvanceTimeAndRunLoop(5s);

        THEN("the GPS state switches to kSilent")
        {
            REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "When there is valid GPS data, the pixel position is set")
{
    // Data, but not yet valid
    hal::RawGpsData raw_data {.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f};

    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);

    REQUIRE_CALL(mock_gps, WaitForData(_)).RETURN(raw_data);
    DoRunLoop();

    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kPositionValid);
    REQUIRE(*state.Get<AS::pixel_position>() == braxen);

    AND_WHEN("there is no data for a few seconds")
    {
        ALLOW_CALL(mock_gps, WaitForData(_)).RETURN(std::nullopt);
        AdvanceTimeAndRunLoop(5s);

        THEN("the GPS state switches to kSilent")
        {
            REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
        }
    }

    AND_WHEN("there is data, but no position for some time")
    {
        raw_data.position = std::nullopt;
        ALLOW_CALL(mock_gps, WaitForData(_)).RETURN(raw_data);
        AdvanceTimeAndRunLoop(10s);

        THEN("the GPS state switches to kNoFix")
        {
            REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kNoFix);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "When demo mode is active, the GPS state is not updated")
{
    state.Set<AS::demo_mode>(true);

    hal::RawGpsData raw_data {.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f};
    REQUIRE_CALL(mock_gps, WaitForData(_)).RETURN(raw_data);
    DoRunLoop();

    // No change to the pixel position, or the GPS state (set by the demo app)
    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
    REQUIRE(*state.Get<AS::pixel_position>() == stockholm);
}

TEST_CASE_FIXTURE(Fixture, "The GPS time is published to the application state")
{
    constexpr uint32_t kUtc = 1774269319;

    REQUIRE(state.Get<AS::gps::utc>() == 0);

    WHEN("data without a time arrives")
    {
        DeliverData({.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f});

        THEN("the GPS time is unset")
        {
            CHECK(state.Get<AS::gps::utc>() == 0);
        }
    }

    WHEN("only a time arrives")
    {
        DeliverData({.utc = kUtc});

        THEN("the GPS time is set, although the position isn't valid")
        {
            CHECK(state.Get<AS::gps::utc>() == kUtc);
            CHECK(state.Get<AS::gps::status>() == GpsStatus::kNoFix);
        }

        AND_WHEN("later data has no time")
        {
            AdvanceTime(1s);
            DeliverData({.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f});

            THEN("the last GPS time is kept")
            {
                CHECK(state.Get<AS::gps::utc>() == kUtc);
            }
        }

        AND_WHEN("a newer time arrives")
        {
            AdvanceTime(1s);
            DeliverData({.utc = kUtc + 1});

            THEN("the GPS time is updated")
            {
                CHECK(state.Get<AS::gps::utc>() == kUtc + 1);
            }
        }
    }

    WHEN("demo mode is active")
    {
        state.Set<AS::demo_mode>(true);
        DeliverData({.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f, .utc = kUtc});

        THEN("the GPS time is left to the demo app, like the position")
        {
            CHECK(state.Get<AS::gps::utc>() == 0);
            CHECK(*state.Get<AS::pixel_position>() == stockholm);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "A valid position is kept while GPS data keeps arriving")
{
    hal::RawGpsData raw_data {.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f};

    DeliverData(raw_data);
    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kPositionValid);

    // No calls expected, i.e., the GPS state should never change
    MockEventNotifier notifier;
    auto c = state.AttachListener<AS::gps::status>(notifier);

    WHEN("valid data arrives every second for a while")
    {
        for (auto i = 0; i < 20; i++)
        {
            AdvanceTime(1s);
            DeliverData(raw_data);

            // The GPS state stays kPositionValid
            REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kPositionValid);
        }
    }
}

TEST_CASE_FIXTURE(Fixture,
                  "When data dries up after a valid position, the GPS state ends up kSilent")
{
    hal::RawGpsData raw_data {.position = kBraxenWgs84, .heading = 1.0f, .speed = 2.0f};

    DeliverData(raw_data);
    REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kPositionValid);

    MockEventNotifier notifier;
    auto c = state.AttachListener<AS::gps::status>(notifier);

    WHEN("there is no data for a long time")
    {
        // Only a single change, directly to kSilent
        REQUIRE_CALL(notifier, Notify())
            .SIDE_EFFECT(CHECK(state.Get<AS::gps::status>() == GpsStatus::kSilent));

        ALLOW_CALL(mock_gps, WaitForData(_)).RETURN(std::nullopt);
        AdvanceTimeAndRunLoop(30s);

        THEN("the GPS state is kSilent")
        {
            REQUIRE(state.Get<AS::gps::status>() == GpsStatus::kSilent);
        }
    }
}

TEST_SUITE_END();
