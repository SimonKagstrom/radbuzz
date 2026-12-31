#pragma once

#include "application_state.hh"
#include "base_thread.hh"
#include "filesystem.hh"
#include "hal/i_pm.hh"
#include "https_client.hh"
#include "i_display_properties.hh"
#include "image.hh"
#include "messages.hh"
#include "mutex.hh"
#include "post_office.hh"
#include "tile_cache_state_machine_base.hh"
#include "tile_regions.hh"
#include "tile_styles.hh"
#include "wgs84_to_osm_point.hh"

#include <array>
#include <atomic>
#include <deque>
#include <etl/queue_spsc_atomic.h>
#include <etl/unordered_set.h>
#include <etl/vector.h>
#include <unordered_map>
#include <unordered_set>

consteval auto
TilesBySize(auto mb)
{
    return mb * 1024 * 1024 / (kTileSize * kTileSize * sizeof(uint16_t));
}
constexpr auto kTileCacheSize = TilesBySize(8);

class ITileHandle
{
public:
    virtual ~ITileHandle() = default;

    virtual const Image& GetImage() const = 0;
};

class TileImage : public SingleColorImage
{
public:
    TileImage()
        : SingleColorImage(kTileSize, kTileSize, 2, 0x0000) // Black tile
    {
    }

    TileImage(const TileImage&) = delete;
    TileImage& operator=(const TileImage&) = delete;

    uint32_t UseCount() const
    {
        return m_use_count.load();
    }

    void BumpUseCount(uint32_t delta = 1)
    {
        m_use_count += delta;
    }

    void SetUseCount(uint32_t count)
    {
        m_use_count = count;
    }

private:
    std::atomic<uint32_t> m_use_count {0};
};

struct TileCacheStateData : TileCacheStateMachineData
{
    struct Running : TileCacheStateMachineData::Running
    {
        // Wakes the thread when there is more to do
        os::TimerHandle continue_timer;
    };
};

class TileCache : public os::BaseThread,
                  public TileCacheStateMachineBase<TileCache, TileCacheStateData>
{
public:
    TileCache(ApplicationState& application_state,
              PostOffice<MSG::AllMessages>& post_office,
              std::unique_ptr<hal::IPm::ILock> pm_lock,
              Filesystem& filesystem,
              HttpsClient& https_client);

    // Context: Another thread (the user interface). Black if not loaded (yet)
    const Image& GetTile(const Tile& at);

private:
    friend TileCacheStateMachineBase;

    // A tile to fetch from the server (or written to disk), which can outlive a style change
    struct StyledTile
    {
        Tile tile;
        TileStyle style;
    };

    enum class LoadResult : uint8_t
    {
        kLoaded,
        kMissing,
        kCorrupt,
    };

    // The most tiles needed to cover the display
    static constexpr auto kMaxPreloadTiles =
        ((hal::GetDisplayExtents().width + kTileSize - 1) / kTileSize + 1) *
        ((hal::GetDisplayExtents().height + kTileSize - 1) / kTileSize + 1);
    // Room for the tiles shown by the UI at another zoom as well
    static_assert(kMaxPreloadTiles <= kTileCacheSize / 2);

    using PreloadTiles = etl::vector<Tile, kMaxPreloadTiles>;

    class WebThread final : public os::BaseThread
    {
    public:
        WebThread(TileCache& parent);

        ~WebThread() final = default;

        // Context: The tile cache thread
        void SetOsmApiKey(std::string api_key);

        bool CanFetchTile() const
        {
            return !m_in_queue.full();
        }

        void FetchTile(const StyledTile& t);

    private:
        std::optional<milliseconds> OnActivation() final;

        TileCache& m_parent;
        etl::queue_spsc_atomic<StyledTile, 8> m_in_queue;

        // Protects the key, which is read again when the disk is mounted
        os::mutex m_mutex;
        std::string m_osm_api_key;
    };

    // TileCacheStateMachineBase, see tile_cache_state_machine.md
    WaitForDisk::Next Evaluate(WaitForDisk&);
    Running::Next Evaluate(Running& state);

    void Enter(Running&);

    void OnTransition(State from, State to);

    void OnStartup() final;
    std::optional<milliseconds> OnActivation() final;

    // Load, download and save what's needed. Returns the time to continue, if there is more to do
    std::optional<milliseconds> HandlePendingData();
    void ReadApiKey();
    void OnPosition(const Point& position);
    void FillFromColdStore();
    // Returns true if stopped early, with more tiles to check on disk
    bool FillFromServer();
    void SaveRegionsIfDirty();
    // The regions of m_style, or empty ones if there are none
    void LoadRegions();
    void SetStyle(TileStyle style);

    // Load from disk to the cache. Missing tiles are requested from the server
    LoadResult LoadTile(const Tile& t);

    // Keep the map around the position in the cache, also when it's not shown
    void PreloadAround(const Point& position);
    // Load the next tile, if any. Returns true if there might be more
    bool PreloadTile();
    void RestartPreload();

    uint8_t EvictTile();
    uint32_t HighestUseCount() const;
    bool IsCached(const Tile& t) const;

    // helpers
    std::string GetTilePath(const Tile& t) const;

    std::optional<std::vector<std::byte>> ReadTile(const Tile& t) const;

    ApplicationState& m_state;
    PostOffice<MSG::AllMessages>& m_post_office;
    std::unique_ptr<hal::IPm::ILock> m_pm_lock;
    Filesystem& m_filesystem;
    HttpsClient& m_https_client;

    TileStyle m_style {TileStyle::kCycle};

    ListenerCookie m_state_listener;
    // Only pulled while the disk is mounted
    ApplicationState::PartialReadOnlyCache<AS::pixel_position, AS::configuration::tile_style>
        m_state_cache;

    SingleColorImage m_black_tile {kTileSize, kTileSize, 2, 0x0000}; // Black tile

    std::array<TileImage, kTileCacheSize> m_image_cache;
    std::array<uint32_t, kTileCacheSize> m_tiles;

    etl::queue_spsc_atomic<Tile, 8> m_get_from_coldstore;
    std::vector<Tile> m_get_from_server;
    std::vector<Tile> m_reload_tiles_from_server;

    PreloadTiles m_preload_tiles;
    // Not to be read from disk again, until written
    PreloadTiles m_preload_failed;
    bool m_preload_pending {false};

    TileRegions m_regions;
    // Written by the web thread
    etl::queue_spsc_atomic<StyledTile, 16> m_written_tiles;
    os::TimerHandle m_region_save_timer;
    bool m_wifi_was_connected {false};

    std::unique_ptr<WebThread> m_web_thread;

    mutable os::mutex m_filesystem_mutex;
};
