#include "blitter_host.hh"
#include "i_display_properties.hh"
#include "screen_slide.hh"
#include "test.hh"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace
{

constexpr int32_t kWidth = hal::GetDisplayExtents().width;
constexpr int32_t kHeight = hal::GetDisplayExtents().height;

static_assert(hal::GetDisplayRotation() == hal::Rotation::k90, "See Fixture::DisplayPixel");

using Direction = ScreenSlide::Direction;

enum class Frame : uint16_t
{
    kOld,
    kNew,
};

// Unique for the frame and row, and almost for the column
constexpr uint16_t
FramePixel(Frame frame, int32_t x, int32_t y)
{
    static_assert(kHeight < 0x1ff);

    return static_cast<uint16_t>(std::to_underlying(frame) << 15 | (x & 0x3f) << 9 | y);
}

// Not a valid frame pixel, since the row is outside the display
constexpr uint16_t kUntouched = 0xffff;

std::vector<uint16_t>
CreateFrame(Frame frame)
{
    std::vector<uint16_t> out;

    out.reserve(kWidth * kHeight);
    for (int32_t y = 0; y < kHeight; ++y)
    {
        for (int32_t x = 0; x < kWidth; ++x)
        {
            out.push_back(FramePixel(frame, x, y));
        }
    }

    return out;
}

class Fixture
{
public:
    ScreenSlide CreateSlide(Direction direction, uint32_t start_time_ms = 0) const
    {
        return ScreenSlide(direction, m_old.data(), m_new.data(), start_time_ms);
    }

    void Draw(const ScreenSlide& slide, uint32_t now_ms)
    {
        auto blits = slide.GetBlits(now_ms, m_panel.data());

        // The PPA doesn't accept empty ones
        CHECK(std::ranges::all_of(blits, [](const auto& op) { return op.height > 0; }));

        std::ranges::fill(m_panel, kUntouched);
        m_blitter.BlitOperations({blits.data(), blits.size()});
    }

    // The number of pixels which don't show the frame, placed at frame_y, in these display rows
    int WrongPixels(Frame frame, int32_t frame_y, int32_t from_y, int32_t to_y) const
    {
        // Every column takes time. Blits are rectangles, so check some, including both edges
        constexpr auto kColumnStep = 17;
        static_assert((kWidth - 1) % kColumnStep == 0);

        auto wrong = 0;

        for (auto y = from_y; y < to_y; ++y)
        {
            for (int32_t x = 0; x < kWidth; x += kColumnStep)
            {
                wrong += DisplayPixel(x, y) != FramePixel(frame, x, y - frame_y);
            }
        }

        return wrong;
    }

    bool ShowsOnly(Frame frame) const
    {
        return WrongPixels(frame, 0, 0, kHeight) == 0;
    }

    // The display row where the frame changes, or kHeight if there is only one
    int32_t Edge() const
    {
        const auto frame_at = [this](int32_t y) { return DisplayPixel(0, y) >> 15; };

        for (int32_t y = 1; y < kHeight; ++y)
        {
            if (frame_at(y) != frame_at(0))
            {
                return y;
            }
        }

        return kHeight;
    }

private:
    // The top left of the display is the top right of the (portrait) panel
    uint16_t DisplayPixel(int32_t x, int32_t y) const
    {
        return m_panel[x * kHeight + kHeight - 1 - y];
    }

    // Never modified, so only created once
    inline static const std::vector<uint16_t> m_old = CreateFrame(Frame::kOld);
    inline static const std::vector<uint16_t> m_new = CreateFrame(Frame::kNew);
    std::vector<uint16_t> m_panel = std::vector<uint16_t>(kWidth * kHeight, kUntouched);

    BlitterHost m_blitter_host;
    hal::IBlitter& m_blitter {m_blitter_host};
};

} // namespace

TEST_SUITE_BEGIN("screen_slide");

TEST_CASE_FIXTURE(Fixture, "a slide starts with the old frame and ends with the new")
{
    for (auto direction : {Direction::kDown, Direction::kUp})
    {
        CAPTURE(static_cast<int>(direction));
        auto slide = CreateSlide(direction, 1000);

        WHEN("it has just started")
        {
            Draw(slide, 1000);

            THEN("only the old frame is visible")
            {
                CHECK_FALSE(slide.IsDone(1000));
                CHECK(ShowsOnly(Frame::kOld));
            }
        }

        WHEN("there is one millisecond left")
        {
            THEN("it's not done")
            {
                CHECK_FALSE(slide.IsDone(1000 + ScreenSlide::kDurationMs - 1));
            }
        }

        WHEN("the duration has passed")
        {
            Draw(slide, 1000 + ScreenSlide::kDurationMs);

            THEN("only the new frame is visible")
            {
                CHECK(slide.IsDone(1000 + ScreenSlide::kDurationMs));
                CHECK(ShowsOnly(Frame::kNew));
            }
        }

        WHEN("the last frame is very late")
        {
            Draw(slide, 100'000);

            THEN("only the new frame is visible")
            {
                CHECK(slide.IsDone(100'000));
                CHECK(ShowsOnly(Frame::kNew));
            }
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "the moving frame is drawn over the one standing still")
{
    // Constant acceleration, so a quarter of the way in half the time
    constexpr auto kQuarter = kHeight / 4;

    WHEN("halfway through a slide down")
    {
        Draw(CreateSlide(Direction::kDown), ScreenSlide::kDurationMs / 2);

        THEN("the old frame has moved down, and reveals the top of the new")
        {
            CHECK(WrongPixels(Frame::kNew, 0, 0, kQuarter) == 0);
            CHECK(WrongPixels(Frame::kOld, kQuarter, kQuarter, kHeight) == 0);
        }
    }

    WHEN("halfway through a slide up")
    {
        Draw(CreateSlide(Direction::kUp), ScreenSlide::kDurationMs / 2);

        THEN("the new frame has moved up, and covers all but the top of the old")
        {
            CHECK(WrongPixels(Frame::kOld, 0, 0, kQuarter) == 0);
            CHECK(WrongPixels(Frame::kNew, kQuarter, kQuarter, kHeight) == 0);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "the whole panel is redrawn on every frame")
{
    // 56 Hz
    constexpr auto kFrameTimeMs = 18;

    for (auto direction : {Direction::kDown, Direction::kUp})
    {
        CAPTURE(static_cast<int>(direction));
        const auto front = direction == Direction::kDown ? Frame::kOld : Frame::kNew;
        const auto back = direction == Direction::kDown ? Frame::kNew : Frame::kOld;
        auto slide = CreateSlide(direction);
        auto last_edge = direction == Direction::kDown ? 0 : kHeight;

        for (auto now = kFrameTimeMs; !slide.IsDone(now); now += kFrameTimeMs)
        {
            CAPTURE(now);
            Draw(slide, now);

            const auto edge = Edge();
            CHECK(WrongPixels(back, 0, 0, edge) == 0);
            CHECK(WrongPixels(front, edge, edge, kHeight) == 0);

            // Never the wrong way
            CHECK((direction == Direction::kDown ? edge > last_edge : edge < last_edge));
            last_edge = edge;
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a slide works when the time wraps")
{
    constexpr auto kStart = std::numeric_limits<uint32_t>::max() - 100;
    auto slide = CreateSlide(Direction::kDown, kStart);

    WHEN("it's halfway, after the wrap")
    {
        constexpr uint32_t kNow = kStart + ScreenSlide::kDurationMs / 2;
        static_assert(kNow < kStart);

        Draw(slide, kNow);

        THEN("it's still sliding")
        {
            CHECK_FALSE(slide.IsDone(kNow));
            CHECK(Edge() == kHeight / 4);
        }
    }

    WHEN("the duration has passed")
    {
        THEN("it's done")
        {
            CHECK(slide.IsDone(kStart + ScreenSlide::kDurationMs));
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "a slide ends directly if the time goes backwards")
{
    auto slide = CreateSlide(Direction::kUp, 1000);

    Draw(slide, 999);

    // I.e., it doesn't get stuck, or draw outside the panel
    CHECK(slide.IsDone(999));
    CHECK(ShowsOnly(Frame::kNew));
}

TEST_SUITE_END();
