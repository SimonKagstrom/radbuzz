#include "tile_cache.hh"

#include "png_decoder.hh"
#include "tile_styles.hh"

#include <algorithm>
#include <mutex>
#include <ranges>

namespace
{

// The regions around visited places to download, per zoom level
constexpr auto kRegionConfigurations = std::array {
    TileRegions::ZoomConfiguration {.zoom = kDefaultZoom, .region_size = 30, .margin = 7},
    TileRegions::ZoomConfiguration {.zoom = kCityZoom, .region_size = 30, .margin = 7},
    TileRegions::ZoomConfiguration {.zoom = kLandscapeZoom, .region_size = 10, .margin = 2},
};

constexpr auto kRegionSaveInterval = 10s;
// Limit the time spent checking for existing tiles on the SD card in one go
constexpr auto kMaxDiskChecksPerActivation = 32;

class TileHandle final : public ITileHandle
{
public:
    explicit TileHandle(Image& image,
                        uint8_t cache_index,
                        std::atomic<uint32_t>& locked_cache_entries)
        : m_image(image)
        , m_cache_index(cache_index)
        , m_locked_cache_entries(locked_cache_entries)
    {
        m_locked_cache_entries |= (1 << m_cache_index);
    }

    ~TileHandle() final
    {
        // Unlock the cache entry
        m_locked_cache_entries &= ~(1 << m_cache_index);
    }

    const Image& GetImage() const final
    {
        return m_image;
    }

private:
    Image& m_image;
    const uint8_t m_cache_index;
    std::atomic<uint32_t>& m_locked_cache_entries;
};


} // namespace

TileCache::TileCache(ApplicationState& application_state,
                     PostOffice<MSG::AllMessages>& post_office,
                     std::unique_ptr<hal::IPm::ILock> pm_lock,
                     Filesystem& filesystem,
                     HttpsClient& https_client)
    : m_state(application_state)
    , m_post_office(post_office)
    , m_pm_lock(std::move(pm_lock))
    , m_filesystem(filesystem)
    , m_https_client(https_client)
    , m_state_listener(m_state.AttachListener<AS::pixel_position,
                                              AS::configuration::tile_style,
                                              AS::disk_volume::mounted>(GetNotifier()))
    , m_state_cache(m_state)
    , m_regions(kRegionConfigurations)
    , m_web_thread(std::make_unique<WebThread>(*this))
{
    std::ranges::fill(m_tiles, 0);
}

void
TileCache::OnStartup()
{
    m_style = m_state.Get<AS::configuration::tile_style>();

    m_web_thread->Start("web_tile_fetcher", 4096);
}

void
TileCache::ReadApiKey()
{
    std::string osm_api_key = OSM_API_KEY;
    if (auto data = m_filesystem.ReadFile(kApiKeyFile))
    {
        if (auto runtime_key = ApiKeyFromFile(*data); !runtime_key.empty())
        {
            osm_api_key = std::move(runtime_key);
        }
        else
        {
            printf("TileCache: no api_key in %s, using the build time key\n", kApiKeyFile);
        }
    }
    m_web_thread->SetOsmApiKey(std::move(osm_api_key));
}

std::optional<milliseconds>
TileCache::OnActivation()
{
    RunStateMachine();

    return std::nullopt;
}

std::optional<milliseconds>
TileCache::HandlePendingData()
{
    const auto& co = m_state_cache.Pull();

    co.OnNewValue<AS::configuration::tile_style>([this](auto style) {
        // Might have been changed before OnStartup()
        if (style != m_style)
        {
            SetStyle(style);
        }
    });

    co.OnNewValue<AS::pixel_position>([this](const auto& position) { OnPosition(position); });

    StyledTile written;
    while (m_written_tiles.pop(written))
    {
        // Not if downloaded before a style change
        if (written.style == m_style)
        {
            m_regions.TileOnDisk(written.tile);

            if (auto it = std::ranges::find(m_preload_failed, written.tile);
                it != m_preload_failed.end())
            {
                m_preload_failed.erase(it);
                m_preload_pending = true;
            }
        }
    }

    auto wifi_connected = m_state.Get<AS::wifi::connected>();
    if (wifi_connected && !m_wifi_was_connected)
    {
        // Retry the tiles which failed last time
        m_regions.RestartRound();
        RestartPreload();
    }
    m_wifi_was_connected = wifi_connected;

    FillFromColdStore();
    auto more_to_check = FillFromServer();
    // Again, in case the server has written them to FS
    FillFromColdStore();

    SaveRegionsIfDirty();

    // Last, and one at a time, since the tiles requested by the UI are more important
    if (m_preload_pending)
    {
        m_preload_pending = PreloadTile();
    }

    if (more_to_check || m_preload_pending)
    {
        // Continue checking the disk soon, but let others run in between
        return 10ms;
    }
    if (m_get_from_server.empty())
    {
        return std::nullopt;
    }

    return 75ms;
}

void
TileCache::OnPosition(const Point& position)
{
    if (position.zoom != kDefaultZoom)
    {
        // Not set yet
        return;
    }

    m_regions.Visit(ToTile(position));
    m_regions.Visit(ToTile(OsmPointToPoint(position, kCityZoom)));
    m_regions.Visit(ToTile(OsmPointToPoint(position, kLandscapeZoom)));
    PreloadAround(position);
}

std::optional<std::vector<std::byte>>
TileCache::ReadTile(const Tile& t) const
{
    auto path = GetTilePath(t);

    // Hold the lock if the web thread is writing (see below for motivation)
    auto lock = std::lock_guard(m_filesystem_mutex);

    return m_filesystem.ReadFile(path);
}

void
TileCache::FillFromColdStore()
{
    Tile t = kInvalidTile;

    // Tiles loaded in this pass
    auto loaded_tiles = 0u;
    auto already_cached = false;

    while (m_get_from_coldstore.pop(t))
    {
        if (IsCached(t))
        {
            already_cached = true;
            continue;
        }

        switch (LoadTile(t))
        {
        case LoadResult::kLoaded:
            if (loaded_tiles == 0)
            {
                // Draw the first tile directly, then the rest when all are loaded
                m_post_office.Send<MSG::tile_loaded>();
            }
            loaded_tiles++;
            break;
        case LoadResult::kCorrupt:
            // Reload it from the server
            if (m_state.Get<AS::wifi::connected>())
            {
                m_reload_tiles_from_server.push_back(t);
            }
            break;
        case LoadResult::kMissing:
            break;
        }
    }

    // Tiles can be requested by the UI while they are preloaded, which it doesn't know about
    if (loaded_tiles > 1 || (loaded_tiles == 0 && already_cached))
    {
        // Awake anyone waiting for tiles (i.e., the UI)
        m_post_office.Send<MSG::tile_loaded>();
    }
}

TileCache::LoadResult
TileCache::LoadTile(const Tile& t)
{
    auto data = ReadTile(t);

    if (!data)
    {
        if (m_state.Get<AS::wifi::connected>())
        {
            m_get_from_server.push_back(t);
        }
        return LoadResult::kMissing;
    }

    auto index = EvictTile();
    // Don't use the old tile while it's overwritten
    m_tiles[index] = 0;

    auto lock = m_pm_lock->FullPower();
    if (!DecodePng(*data, m_image_cache[index]))
    {
        m_image_cache[index].SetUseCount(0);
        return LoadResult::kCorrupt;
    }
    m_tiles[index] = TileId(t);

    return LoadResult::kLoaded;
}

void
TileCache::PreloadAround(const Point& position)
{
    constexpr auto kExtents = hal::GetDisplayExtents();
    const auto first =
        ToTile(position - Point {kExtents.width / 2, kExtents.height / 2, kDefaultZoom});
    const auto last =
        ToTile(position + Point {kExtents.width / 2 - 1, kExtents.height / 2 - 1, kDefaultZoom});

    PreloadTiles tiles;
    for (auto y = first.y; y <= last.y; ++y)
    {
        for (auto x = first.x; x <= last.x; ++x)
        {
            tiles.push_back({x, y, kDefaultZoom});
        }
    }

    if (tiles != m_preload_tiles)
    {
        m_preload_tiles = tiles;
        m_preload_failed.clear();
    }

    // Also if they are the same, since the use count should be updated
    m_preload_pending = true;
}

bool
TileCache::PreloadTile()
{
    // As recently used as the shown ones, to be kept when evicting
    const auto use_count = HighestUseCount();
    for (const auto& t : m_preload_tiles)
    {
        if (auto it = std::ranges::find(m_tiles, TileId(t)); it != m_tiles.end())
        {
            m_image_cache[it - m_tiles.begin()].SetUseCount(use_count);
        }
    }

    for (const auto& t : m_preload_tiles)
    {
        if (IsCached(t) || std::ranges::contains(m_preload_failed, t))
        {
            continue;
        }

        if (LoadTile(t) != LoadResult::kLoaded)
        {
            m_preload_failed.push_back(t);
        }
        return true;
    }

    return false;
}

void
TileCache::RestartPreload()
{
    m_preload_failed.clear();
    m_preload_pending = true;
}

bool
TileCache::FillFromServer()
{
    if (!m_state.Get<AS::wifi::connected>())
    {
        return false;
    }

    auto disk_checks = 0;
    while (m_web_thread->CanFetchTile())
    {
        Tile t;

        if (!m_get_from_server.empty())
        {
            t = m_get_from_server.back();
            m_get_from_server.pop_back();
        }
        else if (disk_checks >= kMaxDiskChecksPerActivation)
        {
            return true;
        }
        else if (auto next = m_regions.NextMissingTile(); next)
        {
            // Second priority, the regions around visited places
            t = *next;
        }
        else
        {
            break;
        }

        if (t.x < 0 || t.y < 0)
        {
            continue;
        }

        auto path = GetTilePath(t);
        disk_checks++;
        if (m_filesystem.FileExists(path))
        {
            // Already got it, e.g., from being requested by the UI
            m_regions.TileOnDisk(t);
            continue;
        }
        m_web_thread->FetchTile({t, m_style});
    }

    while (!m_reload_tiles_from_server.empty() && m_web_thread->CanFetchTile())
    {
        auto t = m_reload_tiles_from_server.back();

        // Invalid tile
        if (t.x < 0 || t.y < 0)
        {
            m_reload_tiles_from_server.pop_back();
            continue;
        }

        m_web_thread->FetchTile({t, m_style});
        m_reload_tiles_from_server.pop_back();
    }

    return false;
}

std::string
TileCache::GetTilePath(const Tile& t) const
{
    return TilePath(m_style, t);
}

void
TileCache::SaveRegionsIfDirty()
{
    if (!m_regions.IsDirty() || (m_region_save_timer && !m_region_save_timer->IsExpired()))
    {
        return;
    }

    m_filesystem.WriteFile(RegionsPath(m_style), m_regions.Serialize());
    m_regions.ClearDirty();

    // Not too often, since it's written for every downloaded tile. Wakes the thread when expired
    m_region_save_timer = StartTimer(kRegionSaveInterval);
}

void
TileCache::LoadRegions()
{
    m_regions = TileRegions(kRegionConfigurations);

    if (auto data = m_filesystem.ReadFile(RegionsPath(m_style));
        data && !m_regions.Deserialize(*data))
    {
        printf("TileCache: Invalid regions file, starting over\n");
    }
}

void
TileCache::SetStyle(TileStyle style)
{
    // Now, since they are replaced below
    if (m_regions.IsDirty())
    {
        m_filesystem.WriteFile(RegionsPath(m_style), m_regions.Serialize());
    }

    m_style = style;
    LoadRegions();

    // The cached tiles are of the old style, so let the UI request them again
    std::ranges::fill(m_tiles, 0);
    for (auto& image : m_image_cache)
    {
        image.SetUseCount(0);
    }
    m_get_from_server.clear();
    m_reload_tiles_from_server.clear();
    RestartPreload();

    m_post_office.Send<MSG::tile_loaded>();
}

uint8_t
TileCache::EvictTile()
{
    uint32_t lowest_use_count = UINT32_MAX;
    uint32_t highest_use_count = 0;
    auto selected = 0u;

    for (auto i = 0u; i < m_tiles.size(); ++i)
    {
        auto& tile = m_image_cache[i];
        auto uc = tile.UseCount();

        /*
         * There is the case where use count wraps, but that should only cause
         * some extra loads from disk.
         */
        if (uc < lowest_use_count)
        {
            lowest_use_count = uc;
            selected = i;
        }
        highest_use_count = std::max(highest_use_count, uc);
    }

    m_image_cache[selected].SetUseCount(highest_use_count + 1);
    return selected;
}

uint32_t
TileCache::HighestUseCount() const
{
    return std::ranges::max(m_image_cache | std::views::transform(&TileImage::UseCount));
}

bool
TileCache::IsCached(const Tile& t) const
{
    return std::ranges::contains(m_tiles, TileId(t));
}

const Image&
TileCache::GetTile(const Tile& at)
{
    auto id = TileId(at);
    auto cached = std::ranges::find(m_tiles, id);

    if (cached != m_tiles.end())
    {
        auto& tile = m_image_cache[cached - m_tiles.begin()];

        tile.BumpUseCount();

        return tile;
    }
    else
    {
        if (m_get_from_coldstore.push(at))
        {
            Awake();
        }
    }

    return m_black_tile;
}


void
TileCache::OnTransition(State from, State to)
{
    printf("TileCache: %s -> %s\n", StateName(from).data(), StateName(to).data());
}


// WaitForDisk
TileCache::WaitForDisk::Next
TileCache::Evaluate(WaitForDisk&)
{
    if (m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kRunning;
    }

    return kStay;
}


// Running
void
TileCache::Enter(Running&)
{
    ReadApiKey();
    MigrateUnstyledTiles(m_filesystem);
    LoadRegions();

    // Also if it's the same as before the disk was unmounted
    OnPosition(*m_state.Get<AS::pixel_position>());
    RestartPreload();

    // The queue only has room for some of the tiles requested while waiting, and they might not
    // be shown anymore. So let the UI request them again
    auto requested = false;
    Tile t = kInvalidTile;
    while (m_get_from_coldstore.pop(t))
    {
        requested = true;
    }
    if (requested)
    {
        m_post_office.Send<MSG::tile_loaded>();
    }
}

TileCache::Running::Next
TileCache::Evaluate(Running& state)
{
    if (!m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kWaitForDisk;
    }

    state.continue_timer = nullptr;
    if (auto next = HandlePendingData(); next)
    {
        state.continue_timer = StartTimer(*next);
    }

    return kStay;
}


// The tile fetcher thread
TileCache::WebThread::WebThread(TileCache& parent)
    : m_parent(parent)
{
}

void
TileCache::WebThread::SetOsmApiKey(std::string api_key)
{
    auto lock = std::lock_guard(m_mutex);

    m_osm_api_key = std::move(api_key);
}

void
TileCache::WebThread::FetchTile(const StyledTile& t)
{
    if (m_in_queue.push(t))
    {
        Awake();
    }
}

std::optional<milliseconds>
TileCache::WebThread::OnActivation()
{
    StyledTile t;

    while (m_in_queue.pop(t))
    {
        // Not the parent's current style, which might have changed since
        auto url = [this, &t]() {
            auto lock = std::lock_guard(m_mutex);
            return TileUrl(t.style, t.tile, m_osm_api_key);
        }();
        auto path = TilePath(t.style, t.tile);

        printf("TileCache: Need tile %ld/%ld. Getting from WEBBEN\n",
               static_cast<long>(t.tile.x),
               static_cast<long>(t.tile.y));
        auto data = m_parent.m_https_client.Get(url);

        if (data)
        {
            // Better would be to save to a temporary name and then rename, but that doesn't work in esp-idf
            auto lock = std::lock_guard(m_parent.m_filesystem_mutex);

            if (m_parent.m_filesystem.WriteFile(path, {data->data(), data->size()}))
            {
                // If full, it will be found on disk later instead
                m_parent.m_written_tiles.push(t);
            }
        }

        // Fetch more (or retry failed)
        m_parent.Awake();
    }

    return std::nullopt;
}
