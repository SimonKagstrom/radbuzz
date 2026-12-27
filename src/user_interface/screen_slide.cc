#include "screen_slide.hh"

#include "i_display_properties.hh"

#include <algorithm>

namespace
{

constexpr int32_t kWidth = hal::GetDisplayExtents().width;
constexpr int32_t kHeight = hal::GetDisplayExtents().height;
constexpr auto kRotation = hal::GetDisplayRotation();
constexpr auto kPanelIsSwapped =
    kRotation == hal::Rotation::k90 || kRotation == hal::Rotation::k270;

} // namespace

hal::BlitOperation
CreatePanelBlit(const uint16_t* frame, uint16_t* panel, int32_t y, int32_t height)
{
    // The rows are columns on the panel if swapped, and in the reverse order for 90/180
    constexpr auto kReversed = kRotation == hal::Rotation::k90 || kRotation == hal::Rotation::k180;
    const auto panel_offset = static_cast<int16_t>(kReversed ? kHeight - y - height : y);

    return {
        .src_data = frame,
        .dst_data = panel,
        .src_width = kWidth,
        .src_height = kHeight,
        .src_stride = kWidth,
        .src_offset_x = 0,
        .src_offset_y = 0,
        // The panel, before rotation
        .dst_stride = kPanelIsSwapped ? kHeight : kWidth,
        .dst_height = kPanelIsSwapped ? kWidth : kHeight,
        .dst_offset_x = kPanelIsSwapped ? panel_offset : int16_t {0},
        .dst_offset_y = kPanelIsSwapped ? int16_t {0} : panel_offset,
        .width = kWidth,
        .height = static_cast<int16_t>(height),
        .rotation = kRotation,
    };
}


ScreenSlide::ScreenSlide(Direction direction,
                         const uint16_t* old_frame,
                         const uint16_t* new_frame,
                         uint32_t start_time_ms)
    : m_front(direction == Direction::kDown ? old_frame : new_frame)
    , m_back(direction == Direction::kDown ? new_frame : old_frame)
    , m_start_time_ms(start_time_ms)
    , m_direction(direction)
{
}

bool
ScreenSlide::IsDone(uint32_t now_ms) const
{
    return now_ms - m_start_time_ms >= kDurationMs;
}

etl::vector<hal::BlitOperation, 2>
ScreenSlide::GetBlits(uint32_t now_ms, uint16_t* panel) const
{
    const auto offset = GetOffset(now_ms);
    etl::vector<hal::BlitOperation, 2> out;

    // Empty blits are not allowed
    if (offset > 0)
    {
        out.push_back(CreatePanelBlit(m_back, panel, 0, offset));
    }
    if (offset < kHeight)
    {
        out.push_back(CreatePanelBlit(m_front, panel, offset, kHeight - offset));
    }

    return out;
}

int32_t
ScreenSlide::GetOffset(uint32_t now_ms) const
{
    const auto elapsed = std::min(now_ms - m_start_time_ms, kDurationMs);
    // Up is down, but backwards in time
    const auto t =
        static_cast<int32_t>(m_direction == Direction::kDown ? elapsed : kDurationMs - elapsed);
    constexpr auto kDuration = static_cast<int32_t>(kDurationMs);

    // Constant acceleration
    return kHeight * t * t / (kDuration * kDuration);
}
