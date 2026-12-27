#pragma once

#include "hal/i_blitter.hh"

#include <cstdint>
#include <etl/vector.h>

/**
 * @brief Create a blit from a rendered frame to the panel, with the display rotation
 *
 * @param frame the frame, with the size of the display
 * @param panel the panel frame buffer
 * @param y where to place the first row of the frame, on the display
 * @param height the number of rows of the frame to blit
 */
hal::BlitOperation
CreatePanelBlit(const uint16_t* frame, uint16_t* panel, int32_t y, int32_t height);


/**
 * Slides a frame vertically over another, like the draggable screens on the Amiga.
 *
 * Both frames are already rendered, so only blits are needed. Doesn't know about LVGL.
 */
class ScreenSlide
{
public:
    enum class Direction : uint8_t
    {
        /// The old frame slides down (accelerating), and reveals the new behind it
        kDown,
        /// The reverse. The new frame slides up (decelerating), and covers the old
        kUp,
    };

    static constexpr uint32_t kDurationMs = 250;

    /** @brief The frames must be valid, and unmodified, during the slide */
    ScreenSlide(Direction direction,
                const uint16_t* old_frame,
                const uint16_t* new_frame,
                uint32_t start_time_ms);

    /** @brief If done, only the new frame is visible */
    bool IsDone(uint32_t now_ms) const;

    /** @brief The blits which fill the panel frame buffer at this time */
    etl::vector<hal::BlitOperation, 2> GetBlits(uint32_t now_ms, uint16_t* panel) const;

private:
    // The first row of the front frame on the display
    int32_t GetOffset(uint32_t now_ms) const;

    // The front is the one which moves
    const uint16_t* m_front;
    const uint16_t* m_back;
    uint32_t m_start_time_ms;
    Direction m_direction;
};
