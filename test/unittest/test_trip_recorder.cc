#include "json_object.hh"
#include "mock_event_notifier.hh"
#include "mock_filesystem.hh"
#include "test.hh"
#include "thread_fixture.hh"
#include "trip_recorder.hh"
#include "wgs84_to_osm_point.hh"

#include <fmt/format.h>
#include <limits>
#include <ranges>
#include <string>
#include <vector>

namespace
{

constexpr uint32_t kUtc = 1774269319;
constexpr GpsPosition kStockholm {59.3293, 18.0686};

class Fixture : public ThreadFixture
{
public:
    // With files which exist before the recorder starts
    explicit Fixture(const std::vector<std::pair<std::string, std::string>>& files = {})
    {
        mock_filesystem::Clear();
        for (const auto& [path, contents] : files)
        {
            mock_filesystem::SetFile(path, contents);
        }

        state.Set<AS::disk_volume::mounted>(true);

        SetThread(&recorder);
        recorder.Start("trip_recorder");

        StartMoving();
    }

    ~Fixture()
    {
        mock_filesystem::Clear();
    }

    // A GPS fix, as written by the GPS reader, moving north a bit every second
    void Fix(uint32_t utc, float speed = 30)
    {
        auto offset = static_cast<float>(utc - kUtc) * 0.0001f;
        FixAt(utc, {kStockholm.latitude + offset, kStockholm.longitude}, speed);
    }

    void FixAt(uint32_t utc, GpsPosition position, float speed = 30)
    {
        {
            // Written on destruction
            auto qw =
                state.CheckoutQueuedWriter<AS::gps::utc, AS::gps::position, AS::pixel_position>();
            qw.Set<AS::gps::utc>(utc);
            qw.Set<AS::gps::position>({.position = position, .speed = speed, .heading = 90});
            qw.Set<AS::pixel_position>(*Wgs84ToOsmPoint(position, kDefaultZoom));
        }

        RunLoopWhileReady();
    }

    void StartMoving()
    {
        state.Set<AS::is_moving>(true);
        RunLoopWhileReady();
    }

    void Stop()
    {
        state.Set<AS::is_moving>(false);
        RunLoopWhileReady();
    }

    void ResetTrip(bool keep_recorded_trip = true)
    {
        post_office.Send(MSG::reset_trip {.keep_recorded_trip = keep_recorded_trip});
        RunLoopWhileReady();
    }

    // The number of new_recorded_trip messages since the last call
    unsigned NewRecordedTrips()
    {
        auto count = 0u;
        m_mailbox->Collect().On<MSG::new_recorded_trip>([&count](auto) { count++; });

        return count;
    }

    static std::string TripPath(uint32_t utc)
    {
        return fmt::format("trips/current/{:08x}.jsl", utc);
    }

    static std::string RawPath(uint32_t utc)
    {
        return fmt::format("trips/raw/{:08x}.jsl", utc);
    }

    static std::string DemoPath(std::string_view directory, uint32_t utc)
    {
        return fmt::format("demo/{}/{:08x}.jsl", directory, utc);
    }

    static Filesystem::DirectoryEntry Entry(uint32_t utc)
    {
        return {fmt::format("{:08x}.jsl", utc), false};
    }

    // The lines of a file, or nothing if it doesn't exist
    std::vector<std::string> Lines(std::string_view path) const
    {
        std::vector<std::string> out;

        if (auto data = filesystem.ReadFile(path))
        {
            auto text = std::string(reinterpret_cast<const char*>(data->data()), data->size());
            for (auto line : std::views::split(text, '\n'))
            {
                if (!line.empty())
                {
                    out.emplace_back(line.begin(), line.end());
                }
            }
        }

        return out;
    }

    std::vector<JsonObject> JsonLines(std::string_view path) const
    {
        std::vector<JsonObject> out;
        for (const auto& line : Lines(path))
        {
            auto json = JsonObject::Parse(line);
            REQUIRE(json);
            out.push_back(std::move(*json));
        }

        return out;
    }

    ApplicationState state;
    PostOffice<MSG::AllMessages> post_office;
    Filesystem filesystem {"/sdcard"};
    TripRecorder recorder {state, post_office, filesystem};

private:
    NullEventNotifier m_notifier;
    std::unique_ptr<Mailbox<MSG::AllMessages>> m_mailbox {
        post_office.Subscribe<MSG::new_recorded_trip>(m_notifier)};
};

// Trips left in current at power-off
class StartupFixture : public Fixture
{
public:
    StartupFixture()
        : Fixture({{"trips/current/69c13387.jsl", "real 1\n"},
                   {"trips/current/69c14000.jsl", "real 2\n"},
                   {"trips/raw/69c10000.jsl", "already raw\n"},
                   {"demo/current/55bbc4a0.jsl", "demo\n"}})
    {
    }
};

// A trip left in current which can't be moved, and a directory which isn't a trip
class StartupConflictFixture : public Fixture
{
public:
    StartupConflictFixture()
        : Fixture({{"trips/current/69c13387.jsl", "new\n"},
                   {"trips/raw/69c13387.jsl", "old\n"},
                   {"trips/current/old/69c10000.jsl", "in a directory\n"}})
    {
    }
};

} // namespace

TEST_SUITE_BEGIN("trip_recorder");

TEST_CASE_FIXTURE(Fixture, "nothing is recorded without a GPS time")
{
    for (auto i = 0; i < 100; i++)
    {
        FixAt(0, {kStockholm.latitude + i * 0.0001f, kStockholm.longitude});
    }
    Stop();

    CHECK(filesystem.ListDirectory("").empty());
}

TEST_CASE_FIXTURE(Fixture, "nothing is recorded while standing still")
{
    Stop();

    Fix(kUtc);
    Fix(kUtc + 1);
    // E.g., if the GPS sees no movement
    StartMoving();
    Stop();

    CHECK(filesystem.ListDirectory("").empty());

    AND_WHEN("the vehicle starts moving")
    {
        StartMoving();
        Fix(kUtc + 2);
        Stop();

        THEN("the trip starts at the first fix while moving")
        {
            auto json = JsonLines(TripPath(kUtc + 2));
            REQUIRE(json.size() == 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "GPS fixes are recorded as JSON lines")
{
    state.Set<AS::current_power_w>(-1234);
    state.Set<AS::battery::soc>(76);

    Fix(kUtc);
    FixAt(kUtc + 1, {-33.935, -18.4245}, 12.25);

    THEN("nothing is written while moving, with a buffer which isn't full")
    {
        CHECK_FALSE(filesystem.FileExists(TripPath(kUtc)));
    }

    AND_WHEN("the vehicle stops")
    {
        Stop();

        THEN("the lines are written to a file named by the time of the first fix")
        {
            CHECK(filesystem.ListDirectory("trips/current") ==
                  std::vector<Filesystem::DirectoryEntry> {{"69c13387.jsl", false}});

            auto lines = Lines(TripPath(kUtc));
            REQUIRE(lines.size() == 2);
            CHECK(lines[0] == R"({"utc":1774269319,"lat":59.329300,"lon":18.068600,)"
                              R"("speed":30.0,"power":-1234,"soc":76})");
        }

        THEN("the trip isn't done, so there's no new recorded trip")
        {
            CHECK(NewRecordedTrips() == 0);
        }

        THEN("the lines are valid JSON")
        {
            auto json = JsonLines(TripPath(kUtc));
            REQUIRE(json.size() == 2);

            CHECK(json[1].Get<uint32_t>("utc") == kUtc + 1);
            CHECK(json[1].Get<double>("lat").value_or(0) == doctest::Approx(-33.935));
            CHECK(json[1].Get<double>("lon").value_or(0) == doctest::Approx(-18.4245));
            CHECK(json[1].Get<double>("speed").value_or(0) == doctest::Approx(12.2).epsilon(0.01));
            CHECK(json[1].Get<int64_t>("power") == -1234);
            CHECK(json[1].Get<int64_t>("soc") == 76);
        }

        AND_WHEN("it starts moving again")
        {
            StartMoving();
            Fix(kUtc + 100);
            Stop();

            THEN("the trip continues in the same file")
            {
                auto json = JsonLines(TripPath(kUtc));
                REQUIRE(json.size() == 3);
                CHECK(json[2].Get<uint32_t>("utc") == kUtc + 100);
            }
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "the lines are written when the buffer is full")
{
    // Fill the buffer
    auto utc = kUtc;
    while (!filesystem.FileExists(TripPath(kUtc)))
    {
        Fix(utc++);
        REQUIRE(utc - kUtc < TripRecorder::kBufferSize);
    }

    auto written = Lines(TripPath(kUtc)).size();
    CHECK(written == utc - kUtc);

    AND_WHEN("more fixes arrive, and the vehicle stops")
    {
        Fix(utc++);
        Fix(utc++);
        Stop();

        THEN("they are appended, in order")
        {
            auto json = JsonLines(TripPath(kUtc));
            REQUIRE(json.size() == written + 2);
            for (auto i = 0u; i < json.size(); i++)
            {
                CHECK(json[i].Get<uint32_t>("utc") == kUtc + i);
            }
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "fixes without a new GPS time are skipped")
{
    // E.g., a position update without an RMC sentence
    Fix(kUtc);
    FixAt(kUtc, {1, 2}, 40);
    Fix(kUtc + 1);
    Stop();

    auto json = JsonLines(TripPath(kUtc));
    REQUIRE(json.size() == 2);
    CHECK(json[0].Get<double>("speed") == 30.0);
}

TEST_CASE_FIXTURE(Fixture, "numbers are formatted with a fixed number of decimals")
{
    constexpr uint32_t kSmallUtc = 0x1234;

    FixAt(kSmallUtc, {-0.5, 0}, 0);
    // Rounding which carries into the integer part, and a tiny negative which rounds to zero
    FixAt(kSmallUtc + 1, {0.9999996, -0.0000004}, 29.96);
    FixAt(kSmallUtc + 2, {1, 2}, std::numeric_limits<float>::quiet_NaN());
    Stop();

    THEN("the file name is zero-padded")
    {
        CHECK(filesystem.ListDirectory("trips/current") ==
              std::vector<Filesystem::DirectoryEntry> {{"00001234.jsl", false}});
    }

    THEN("values are rounded, keeping the sign of negative values above -1")
    {
        auto lines = Lines(TripPath(kSmallUtc));
        REQUIRE(lines.size() == 3);
        CHECK(lines[0] == R"({"utc":4660,"lat":-0.500000,"lon":0.000000,)"
                          R"("speed":0.0,"power":0,"soc":0})");
        CHECK(lines[1] == R"({"utc":4661,"lat":1.000000,"lon":0.000000,)"
                          R"("speed":30.0,"power":0,"soc":0})");
    }

    THEN("a value which isn't finite is written as null, so that the line is still valid JSON")
    {
        auto json = JsonLines(TripPath(kSmallUtc));
        REQUIRE(json.size() == 3);
        // Present, but not a number
        CHECK(json[2].Contains("speed"));
        CHECK_FALSE(json[2].Get<double>("speed"));
        CHECK(json[2].Get<double>("lat") == 1.0);
    }
}

TEST_CASE_FIXTURE(Fixture, "demo trips are recorded separately")
{
    using Entries = std::vector<Filesystem::DirectoryEntry>;

    state.Set<AS::demo_mode>(true);

    Fix(kUtc);
    Fix(kUtc + 1);
    Stop();

    CHECK(filesystem.ListDirectory("") == Entries {{"demo", true}});
    CHECK(JsonLines(DemoPath("current", kUtc)).size() == 2);

    AND_WHEN("the trip is reset")
    {
        ResetTrip();

        THEN("it's moved to the demo raw, and announced")
        {
            CHECK(filesystem.ListDirectory("demo/current").empty());
            CHECK(JsonLines(DemoPath("raw", kUtc)).size() == 2);
            CHECK(NewRecordedTrips() == 1);
        }

        AND_WHEN("demo mode ends")
        {
            // The demo app resets the trip on demo mode changes
            state.Set<AS::demo_mode>(false);
            ResetTrip();

            StartMoving();
            Fix(kUtc + 2);
            Stop();

            THEN("the next trip is a real one")
            {
                CHECK(JsonLines(TripPath(kUtc + 2)).size() == 1);
                CHECK(filesystem.ListDirectory("demo/current").empty());
            }
        }
    }

    AND_WHEN("demo mode ends during a trip")
    {
        StartMoving();
        Fix(kUtc + 2);

        // The demo app resets the trip on demo mode changes, without keeping it when turned off
        state.Set<AS::demo_mode>(false);
        ResetTrip(false);

        THEN("the demo trip is removed, without announcing it")
        {
            CHECK(filesystem.ListDirectory("demo/current").empty());
            CHECK(filesystem.ListDirectory("demo/raw").empty());
            CHECK(NewRecordedTrips() == 0);
        }

        AND_WHEN("a fix arrives")
        {
            Fix(kUtc + 3);
            Stop();

            THEN("it starts a real trip")
            {
                CHECK(JsonLines(TripPath(kUtc + 3)).size() == 1);
                CHECK(filesystem.ListDirectory("demo/current").empty());
            }
        }
    }

    AND_WHEN("demo mode ends before the buffer is written")
    {
        ResetTrip();
        NewRecordedTrips();
        StartMoving();
        Fix(kUtc + 2);

        state.Set<AS::demo_mode>(false);
        ResetTrip(false);

        THEN("nothing is left of the trip")
        {
            CHECK_FALSE(filesystem.FileExists(DemoPath("current", kUtc + 2)));
            CHECK_FALSE(filesystem.FileExists(DemoPath("raw", kUtc + 2)));
            CHECK(NewRecordedTrips() == 0);

            AND_THEN("the trip kept before is still there")
            {
                CHECK(JsonLines(DemoPath("raw", kUtc)).size() == 2);
            }
        }
    }

    AND_WHEN("demo mode ends without a trip reset")
    {
        state.Set<AS::demo_mode>(false);
        StartMoving();
        Fix(kUtc + 2);
        Stop();

        THEN("the trip stays a demo trip")
        {
            CHECK(JsonLines(DemoPath("current", kUtc)).size() == 3);
            CHECK_FALSE(filesystem.FileExists(TripPath(kUtc)));
        }
    }
}

TEST_CASE_FIXTURE(StartupFixture, "trips left from before a power-off are closed at startup")
{
    using Entries = std::vector<Filesystem::DirectoryEntry>;

    THEN("real trips are moved to raw, and announced")
    {
        CHECK(filesystem.ListDirectory("trips/current").empty());
        CHECK(filesystem.ListDirectory("trips/raw") ==
              Entries {{"69c10000.jsl", false}, {"69c13387.jsl", false}, {"69c14000.jsl", false}});
        CHECK(Lines("trips/raw/69c13387.jsl") == std::vector<std::string> {"real 1"});
        CHECK(NewRecordedTrips() == 2);
    }

    THEN("demo trips are removed")
    {
        CHECK(filesystem.ListDirectory("demo/current").empty());
        CHECK(filesystem.ListDirectory("demo/raw").empty());
    }

    AND_WHEN("a fix arrives")
    {
        Fix(kUtc + 1000);
        Stop();

        THEN("it starts a new trip")
        {
            CHECK(filesystem.ListDirectory("trips/current") == Entries {Entry(kUtc + 1000)});
        }
    }
}

TEST_CASE_FIXTURE(StartupConflictFixture, "trips which can't be closed at startup are left")
{
    using Entries = std::vector<Filesystem::DirectoryEntry>;

    CHECK(filesystem.ListDirectory("trips/current") ==
          Entries {{"69c13387.jsl", false}, {"old", true}});
    CHECK(Lines("trips/raw/69c13387.jsl") == std::vector<std::string> {"old"});
    CHECK(filesystem.FileExists("trips/current/old/69c10000.jsl"));
    CHECK(NewRecordedTrips() == 0);
}

TEST_CASE_FIXTURE(Fixture, "startup without trips left does nothing")
{
    CHECK(filesystem.ListDirectory("").empty());
    CHECK(NewRecordedTrips() == 0);
}

TEST_CASE_FIXTURE(Fixture, "an unchanged pixel position isn't recorded")
{
    // Less than a meter apart, i.e., GPS noise
    const GpsPosition nearby {kStockholm.latitude, kStockholm.longitude + 0.000005f};
    REQUIRE(!(nearby == kStockholm));
    REQUIRE(*Wgs84ToOsmPoint(nearby, kDefaultZoom) == *Wgs84ToOsmPoint(kStockholm, kDefaultZoom));

    FixAt(kUtc, kStockholm);
    FixAt(kUtc + 1, kStockholm);
    FixAt(kUtc + 2, nearby);
    Stop();

    CHECK(JsonLines(TripPath(kUtc)).size() == 1);
}

TEST_CASE_FIXTURE(Fixture, "stopping without any fixes writes nothing")
{
    Stop();
    StartMoving();
    Stop();

    CHECK(filesystem.ListDirectory("").empty());
}

TEST_CASE_FIXTURE(Fixture, "a trip reset moves the trip to raw")
{
    using Entries = std::vector<Filesystem::DirectoryEntry>;

    Fix(kUtc);
    Fix(kUtc + 1);

    WHEN("the trip is reset while moving")
    {
        ResetTrip();

        THEN("the buffered lines are written, and the trip is moved")
        {
            CHECK(filesystem.ListDirectory("trips/current").empty());
            CHECK(filesystem.ListDirectory("trips/raw") == Entries {Entry(kUtc)});
            CHECK(JsonLines(RawPath(kUtc)).size() == 2);
        }

        THEN("a new recorded trip is announced")
        {
            CHECK(NewRecordedTrips() == 1);
        }

        AND_WHEN("more fixes arrive")
        {
            Fix(kUtc + 10);
            Fix(kUtc + 11);
            Stop();

            THEN("they start a new trip, and the old one is unchanged")
            {
                CHECK(filesystem.ListDirectory("trips/current") == Entries {Entry(kUtc + 10)});
                CHECK(JsonLines(TripPath(kUtc + 10)).size() == 2);
                CHECK(JsonLines(RawPath(kUtc)).size() == 2);
            }

            AND_WHEN("that trip is reset as well")
            {
                REQUIRE(NewRecordedTrips() == 1);
                ResetTrip();

                THEN("both trips are in raw, and the second one is announced")
                {
                    CHECK(filesystem.ListDirectory("trips/current").empty());
                    CHECK(filesystem.ListDirectory("trips/raw") ==
                          Entries {Entry(kUtc), Entry(kUtc + 10)});
                    CHECK(NewRecordedTrips() == 1);
                }
            }
        }
    }

    WHEN("the trip is reset after stopping")
    {
        Stop();
        REQUIRE(filesystem.FileExists(TripPath(kUtc)));

        ResetTrip();

        THEN("the written trip is moved, and announced")
        {
            CHECK_FALSE(filesystem.FileExists(TripPath(kUtc)));
            CHECK(JsonLines(RawPath(kUtc)).size() == 2);
            CHECK(NewRecordedTrips() == 1);
        }
    }

    WHEN("the trip is reset twice")
    {
        ResetTrip();
        ResetTrip();

        THEN("the second reset does nothing")
        {
            CHECK(filesystem.ListDirectory("trips/current").empty());
            CHECK(filesystem.ListDirectory("trips/raw") == Entries {Entry(kUtc)});
            CHECK(NewRecordedTrips() == 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a trip reset can drop the trip")
{
    Fix(kUtc);
    Stop();
    StartMoving();
    Fix(kUtc + 1);

    ResetTrip(false);

    THEN("it's removed, also what wasn't written yet, without announcing it")
    {
        CHECK(filesystem.ListDirectory("trips/current").empty());
        CHECK(filesystem.ListDirectory("trips/raw").empty());
        CHECK(NewRecordedTrips() == 0);
    }

    AND_WHEN("more fixes arrive")
    {
        Fix(kUtc + 2);
        ResetTrip();

        THEN("they start a new trip, which is kept")
        {
            CHECK(JsonLines(RawPath(kUtc + 2)).size() == 1);
            CHECK(NewRecordedTrips() == 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a trip reset without a trip does nothing")
{
    ResetTrip();

    CHECK(filesystem.ListDirectory("").empty());
    CHECK(NewRecordedTrips() == 0);

    AND_WHEN("a fix arrives")
    {
        Fix(kUtc);
        Stop();

        THEN("a trip is started as usual")
        {
            CHECK(JsonLines(TripPath(kUtc)).size() == 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a trip which can't be moved is left in current")
{
    // E.g., a trip with the same name from before
    mock_filesystem::SetFile(RawPath(kUtc), "old");

    Fix(kUtc);
    ResetTrip();

    CHECK(JsonLines(TripPath(kUtc)).size() == 1);
    CHECK(Lines(RawPath(kUtc)) == std::vector<std::string> {"old"});
    // Nothing new in raw
    CHECK(NewRecordedTrips() == 0);

    AND_WHEN("more fixes arrive")
    {
        Fix(kUtc + 10);
        Stop();

        THEN("they still start a new trip")
        {
            CHECK(JsonLines(TripPath(kUtc)).size() == 1);
            CHECK(JsonLines(TripPath(kUtc + 10)).size() == 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "lines which can't be written are dropped")
{
    // A file in the way of the directory
    mock_filesystem::SetFile("trips/current", "in the way");

    Fix(kUtc);
    Stop();

    CHECK_FALSE(filesystem.FileExists(TripPath(kUtc)));

    AND_WHEN("the problem goes away")
    {
        REQUIRE(filesystem.Remove("trips/current"));

        StartMoving();
        Fix(kUtc + 1);
        Stop();

        THEN("only the new lines are written")
        {
            auto json = JsonLines(TripPath(kUtc));
            REQUIRE(json.size() == 1);
            CHECK(json[0].Get<uint32_t>("utc") == kUtc + 1);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a trip continues when the disk has been away")
{
    Fix(kUtc);
    Stop();
    StartMoving();
    // Not written yet
    Fix(kUtc + 1);

    state.Set<AS::disk_volume::mounted>(false);
    RunLoopWhileReady();
    Fix(kUtc + 2);
    Fix(kUtc + 3);
    Stop();
    REQUIRE(Lines(TripPath(kUtc)).size() == 1);

    // From another trip
    mock_filesystem::SetFile(TripPath(kUtc - 100), "old\n");

    WHEN("the disk is mounted again")
    {
        state.Set<AS::disk_volume::mounted>(true);
        StartMoving();

        THEN("the unwritten lines are written")
        {
            auto lines = JsonLines(TripPath(kUtc));
            REQUIRE(lines.size() == 2);
            CHECK(lines[1].Get<uint32_t>("utc") == kUtc + 1);
        }

        THEN("only the other trip is closed")
        {
            CHECK(filesystem.FileExists(TripPath(kUtc)));
            CHECK_FALSE(filesystem.FileExists(RawPath(kUtc)));
            CHECK(filesystem.FileExists(RawPath(kUtc - 100)));
            CHECK(NewRecordedTrips() == 1);
        }

        AND_WHEN("another fix arrives")
        {
            Fix(kUtc + 4);
            Stop();

            THEN("it's in the same file, without the ones from when the disk was away")
            {
                std::vector<uint32_t> times;
                for (const auto& json : JsonLines(TripPath(kUtc)))
                {
                    times.push_back(*json.Get<uint32_t>("utc"));
                }

                // The last fix before mounting is still the current position then
                CHECK(times == std::vector {kUtc, kUtc + 1, kUtc + 3, kUtc + 4});
            }
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "trips are closed when the disk is mounted after startup")
{
    state.Set<AS::disk_volume::mounted>(false);
    mock_filesystem::SetFile(TripPath(kUtc), "old\n");

    TripRecorder second {state, post_office, filesystem};
    SetThread(&second);
    second.Start("trip_recorder_2");
    RunLoopWhileReady();
    REQUIRE(filesystem.FileExists(TripPath(kUtc)));

    state.Set<AS::disk_volume::mounted>(true);
    RunLoopWhileReady();

    CHECK_FALSE(filesystem.FileExists(TripPath(kUtc)));
    CHECK(filesystem.FileExists(RawPath(kUtc)));
}

TEST_SUITE_END();
