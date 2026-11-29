// The messages specific to radbuzz
#pragma once

#include <cstdint>
#include <string>
#include <tuple>

namespace MSG
{

struct tile_loaded
{
};

struct reset_trip
{
    /// Keep the recorded trip, or drop it (e.g., when demo mode is turned off)
    bool keep_recorded_trip {true};
};

struct new_recorded_trip
{
};

struct new_compacted_trip
{
};

// Show the about box (version, map attribution)
struct show_about
{
};

using RadbuzzMessages =
    std::tuple<tile_loaded, reset_trip, new_recorded_trip, new_compacted_trip, show_about>;

} // namespace MSG
