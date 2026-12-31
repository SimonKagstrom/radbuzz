#include "i_display_properties.hh"
#include "mock_filesystem.hh"
#include "test.hh"
#include "thread_fixture.hh"
#include "tile_cache.hh"

#include <algorithm>
#include <functional>
#include <unordered_set>
#include <vector>

namespace
{

constexpr int32_t kWidth = hal::GetDisplayExtents().width;
constexpr int32_t kHeight = hal::GetDisplayExtents().height;

// Taken when a tile is decoded, i.e., once per tile read from disk
class CountingLock final : public hal::IPm::ILock
{
public:
    CountingLock(size_t& count, std::function<void()>& on_lock)
        : m_count(count)
        , m_on_lock(on_lock)
    {
    }

    void Lock() final
    {
        m_count++;
        m_on_lock();
    }

    void Unlock() final
    {
    }

private:
    size_t& m_count;
    std::function<void()>& m_on_lock;
};

// The tiles needed to cover an area, centered on the position
std::vector<Tile>
TilesAround(const Point& position, uint8_t zoom, int32_t width = kWidth, int32_t height = kHeight)
{
    const auto center = OsmPointToPoint(position, zoom);
    const auto first = ToTile(center - Point {width / 2, height / 2, zoom});
    const auto last = ToTile(center + Point {width / 2 - 1, height / 2 - 1, zoom});
    std::vector<Tile> out;

    for (auto y = first.y; y <= last.y; ++y)
    {
        for (auto x = first.x; x <= last.x; ++x)
        {
            out.push_back({x, y, zoom});
        }
    }

    return out;
}

class Fixture : public ThreadFixture
{
public:
    Fixture()
    {
        mock_filesystem::Clear();

        SetThread(&cache);
        // Only the tile cache itself is run, not the thread which downloads tiles
        m_on_web_thread_start =
            NAMED_ALLOW_CALL(*m_kernel_mock, OnThreadStart(_)).LR_WITH(IsWebThread(_1));

        state.Set<AS::disk_volume::mounted>(true);
        cache.Start("tile_cache");
        Run();
        // From m_black_tile below
        TileLoadedMessages();
    }

    ~Fixture()
    {
        mock_filesystem::Clear();
    }

    // More than enough to load everything around a position
    void Run()
    {
        AdvanceTimeAndRunLoop(1s);
    }

    void MoveTo(const Point& position)
    {
        state.Set<AS::pixel_position>(position);
        Run();
    }

    void CreateTiles(const std::vector<Tile>& tiles, TileStyle style = TileStyle::kCycle)
    {
        const auto png = TileStyleSample(style);

        for (const auto& t : tiles)
        {
            mock_filesystem::SetFile(TilePath(style, t),
                                     {reinterpret_cast<const char*>(png.data()), png.size()});
        }
    }

    // Like the UI on redraw. Returns the number of black tiles
    size_t Draw(const std::vector<Tile>& tiles)
    {
        return std::ranges::count_if(
            tiles, [this](const auto& t) { return &cache.GetTile(t) == m_black_tile; });
    }

    // Redraw until everything is visible
    void DrawUntilLoaded(const std::vector<Tile>& tiles)
    {
        for (auto i = 0; i < 10 && Draw(tiles) != 0; ++i)
        {
            Run();
        }
    }

    size_t TileLoadedMessages()
    {
        size_t count = 0;

        m_mailbox->Collect().On<MSG::tile_loaded>([&count](auto...) { count++; });

        return count;
    }

    // In the middle of a tile, so that small moves need the same tiles
    const Point home = ToPoint({18028, 9632, kDefaultZoom}) + Point {128, 128, kDefaultZoom};
    const std::vector<Tile> home_tiles = TilesAround(home, kDefaultZoom);

    size_t loads {0};
    std::function<void()> on_load {[]() { /* NOP */ }};

    ApplicationState state;
    PostOffice<MSG::AllMessages> post_office;
    Filesystem filesystem {"."};
    HttpsClient https_client;
    TileCache cache {state,
                     post_office,
                     std::make_unique<CountingLock>(loads, on_load),
                     filesystem,
                     https_client};

private:
    bool IsWebThread(os::ThreadHandle thread)
    {
        // The tile cache is started first
        if (!m_cache_thread)
        {
            m_cache_thread = thread;
        }

        return thread != m_cache_thread;
    }

    std::shared_ptr<os::MockKernel> m_kernel_mock {os::detail::GetKernelMock()};
    os::ThreadHandle m_cache_thread {nullptr};
    std::unique_ptr<trompeloeil::expectation> m_on_web_thread_start;

    os::binary_semaphore m_mailbox_semaphore {0};
    std::unique_ptr<Mailbox<MSG::AllMessages>> m_mailbox {
        post_office.Subscribe<MSG::tile_loaded>(m_mailbox_semaphore)};

    // From a tile which is never on disk
    const Image* m_black_tile {&cache.GetTile({1, 1, kLandscapeZoom})};
};

} // namespace

TEST_SUITE_BEGIN("tile_cache");

TEST_CASE_FIXTURE(Fixture, "the map around the position is loaded before it's shown")
{
    CreateTiles(home_tiles);
    MoveTo(home);

    THEN("the tiles are loaded, once each")
    {
        CHECK(loads == home_tiles.size());
        CHECK(Draw(home_tiles) == 0);
    }

    THEN("the UI isn't redrawn, since it didn't ask for them")
    {
        CHECK(TileLoadedMessages() == 0);
    }

    WHEN("moving within the same tiles")
    {
        for (auto i = 1; i < 10; ++i)
        {
            MoveTo(home + Point {i, i, kDefaultZoom});
        }

        THEN("nothing more is read from disk")
        {
            CHECK(loads == home_tiles.size());
        }
    }

    WHEN("moving one tile to the right")
    {
        const auto next = home + Point {kTileSize, 0, kDefaultZoom};
        const auto next_tiles = TilesAround(next, kDefaultZoom);
        const size_t rows = next_tiles.back().y - next_tiles.front().y + 1;

        CreateTiles(next_tiles);
        MoveTo(next);

        THEN("only the new column is loaded")
        {
            CHECK(loads == home_tiles.size() + rows);
            CHECK(Draw(next_tiles) == 0);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "tiles aren't loaded over and over when another zoom level is shown")
{
    auto zoom = kCityZoom;
    auto width = kWidth;
    auto height = kHeight;

    WHEN("the city zoom is shown")
    {
    }
    WHEN("the landscape zoom is shown")
    {
        zoom = kLandscapeZoom;
    }
    WHEN("the city zoom is shown, with a rotated map (which needs more tiles)")
    {
        width = 960;
        height = 960;
    }

    // Far more tiles than what fits in the cache
    constexpr auto kSteps = 24;
    constexpr auto kStepSize = kTileSize / 2;

    std::unordered_set<Tile> needed;
    std::vector<Tile> preloaded;

    for (auto i = 0; i < kSteps; ++i)
    {
        const auto position = home + Point {i * kStepSize, i * kStepSize, kDefaultZoom};
        const auto shown = TilesAround(position, zoom, width, height);
        preloaded = TilesAround(position, kDefaultZoom);

        for (const auto& tiles : {shown, preloaded})
        {
            for (const auto& t : tiles)
            {
                if (needed.insert(t).second)
                {
                    CreateTiles({t});
                }
            }
        }

        MoveTo(position);
        DrawUntilLoaded(shown);
        // Redrawn more often than the position changes
        for (auto redraw = 0; redraw < 5; ++redraw)
        {
            Draw(shown);
        }
    }

    REQUIRE(needed.size() > kTileCacheSize);

    // Each tile is read from disk once, and the default zoom is ready
    CHECK(loads == needed.size());
    CHECK(Draw(preloaded) == 0);
}

TEST_CASE_FIXTURE(Fixture, "the map around the position is kept when looking around elsewhere")
{
    CreateTiles(home_tiles);
    MoveTo(home);

    std::unordered_set<Tile> needed {home_tiles.begin(), home_tiles.end()};

    // Drag the map far away, while the position still changes a little
    for (auto i = 1; i < 30; ++i)
    {
        const auto elsewhere =
            TilesAround(home + Point {(10 + i) * kTileSize, 0, kDefaultZoom}, kDefaultZoom);

        CreateTiles(elsewhere);
        needed.insert(elsewhere.begin(), elsewhere.end());

        // Vertically, where there is margin enough to not need other tiles
        MoveTo(home + Point {0, i, kDefaultZoom});
        DrawUntilLoaded(elsewhere);
    }

    REQUIRE(needed.size() > kTileCacheSize);

    // Kept all the time, i.e., not evicted and loaded again
    CHECK(loads == needed.size());
    CHECK(Draw(home_tiles) == 0);
}

TEST_CASE_FIXTURE(Fixture, "tiles requested by the UI are loaded before the rest of the preload")
{
    const auto city_tile = ToTile(OsmPointToPoint(home, kCityZoom));
    CreateTiles(home_tiles);
    CreateTiles({city_tile});

    state.Set<AS::pixel_position>(home);
    REQUIRE(DoRunLoop());
    REQUIRE(loads == 1);

    CHECK(Draw({city_tile}) == 1);
    REQUIRE(DoRunLoop());

    CHECK(Draw({city_tile}) == 0);
    CHECK(TileLoadedMessages() == 1);
    CHECK(loads < home_tiles.size());

    // The rest is loaded afterwards
    Run();
    CHECK(Draw(home_tiles) == 0);
}

TEST_CASE_FIXTURE(Fixture, "the UI is told about a tile which it requested during the preload")
{
    CreateTiles(home_tiles);

    // The UI draws the tile while it's being decoded
    on_load = [this]() {
        if (loads == 1)
        {
            CHECK(Draw({home_tiles.front()}) == 1);
        }
    };
    MoveTo(home);

    CHECK(TileLoadedMessages() > 0);
    CHECK(loads == home_tiles.size());
}

TEST_CASE_FIXTURE(Fixture, "missing tiles are not tried again on every position change")
{
    const auto missing = home_tiles.back();
    CreateTiles({home_tiles.begin(), home_tiles.end() - 1});
    MoveTo(home);
    REQUIRE(loads == home_tiles.size() - 1);

    // Without telling the tile cache, so only found if it tries again
    CreateTiles({missing});
    MoveTo(home + Point {1, 0, kDefaultZoom});
    REQUIRE(loads == home_tiles.size() - 1);

    WHEN("the wifi is connected")
    {
        state.Set<AS::wifi::connected>(true);
        // Noticed when running for another reason
        MoveTo(home + Point {2, 0, kDefaultZoom});

        THEN("the tile is tried again")
        {
            CHECK(loads == home_tiles.size());
            CHECK(Draw(home_tiles) == 0);
        }
    }

    WHEN("moving to other tiles, and back")
    {
        MoveTo(home + Point {0, 100 * kTileSize, kDefaultZoom});
        MoveTo(home);

        THEN("the tile is tried again")
        {
            CHECK(loads == home_tiles.size());
            CHECK(Draw(home_tiles) == 0);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a corrupt tile is decoded once, and doesn't stop the others")
{
    CreateTiles(home_tiles);
    mock_filesystem::SetFile(TilePath(TileStyle::kCycle, home_tiles.front()), "not a PNG");

    WHEN("without wifi")
    {
    }
    WHEN("connected to wifi")
    {
        state.Set<AS::wifi::connected>(true);
    }

    for (auto i = 0; i < 5; ++i)
    {
        MoveTo(home + Point {i, 0, kDefaultZoom});
    }

    CHECK(loads == home_tiles.size());
    CHECK(Draw(home_tiles) == 1);
}

TEST_CASE_FIXTURE(Fixture, "the map is loaded again when the style is changed")
{
    CreateTiles(home_tiles);
    CreateTiles(home_tiles, TileStyle::kAtlas);
    MoveTo(home);
    REQUIRE(loads == home_tiles.size());

    state.Set<AS::configuration::tile_style>(TileStyle::kAtlas);
    Run();

    CHECK(loads == 2 * home_tiles.size());
    CHECK(Draw(home_tiles) == 0);
}

TEST_CASE_FIXTURE(Fixture, "nothing is loaded if the position isn't set")
{
    CreateTiles(TilesAround({kWidth, kHeight, kDefaultZoom}, kDefaultZoom));

    // The default is at zoom 0
    MoveTo({kWidth, kHeight, 0});

    CHECK(loads == 0);
}

TEST_CASE_FIXTURE(Fixture, "positions in the corner of the world are handled")
{
    const std::vector<Tile> corner {{0, 0, kDefaultZoom}, {1, 0, kDefaultZoom}};

    CreateTiles(corner);
    state.Set<AS::wifi::connected>(true);
    MoveTo({0, 0, kDefaultZoom});

    CHECK(loads == corner.size());
    CHECK(Draw(corner) == 0);
}

TEST_CASE_FIXTURE(Fixture, "nothing is loaded until the disk is mounted")
{
    state.Set<AS::disk_volume::mounted>(false);
    Run();

    CreateTiles(home_tiles);
    MoveTo(home);
    AdvanceTimeAndRunLoop(1min);

    CHECK(loads == 0);
    CHECK(Draw(home_tiles) == home_tiles.size());
    // Would replace the regions on the disk
    CHECK_FALSE(filesystem.FileExists(RegionsPath(TileStyle::kCycle)));

    WHEN("the disk is mounted")
    {
        state.Set<AS::disk_volume::mounted>(true);
        Run();

        THEN("the UI is told to request the tiles again, which are now loaded")
        {
            CHECK(TileLoadedMessages() == 1);
            CHECK(loads == home_tiles.size());
            CHECK(Draw(home_tiles) == 0);
        }

        THEN("the position is part of the saved regions")
        {
            CHECK(filesystem.FileExists(RegionsPath(TileStyle::kCycle)));
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "loaded tiles are still shown when the disk is unmounted")
{
    CreateTiles(home_tiles);
    MoveTo(home);

    state.Set<AS::disk_volume::mounted>(false);
    Run();

    CHECK(Draw(home_tiles) == 0);
}

TEST_SUITE_END();
