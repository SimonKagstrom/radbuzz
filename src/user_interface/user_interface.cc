#include "user_interface.hh"

#include "clock_widget.hh"
#include "incoming_call_screen.hh"
#include "indicators.hh"
#include "map_screen.hh"
#include "navigation_widget.hh"
#include "ota_update_screen.hh"
#include "painter.hh"
#include "settings/settings_menu_screen.hh"
#include "side_pane.hh"
#include "speedometer_only_screen.hh"
#include "trip_meter_screen.hh"
#include "version.hh"

#include <fmt/format.h>
#include <radbuzz_font_22.h>
#include <radbuzz_symbols_22.h>
#include <radbuzz_symbols_40.h>

enum IndicatorType
{
    kBattery,
    kOverheated,
    kHome,
    kGpsLost,
    kPaused,
    kWifi,
    kBluetooth,
    kCallOngoing,

    kValueCount,
};

namespace
{

// The small status icons (paused, wifi, bluetooth), at the bottom of the indicator column
constexpr auto kStatusIndicatorRowSpacing = 28;
constexpr auto kStatusIndicatorTopY = 290;
// Just above the bottom of the screen on the map
constexpr auto kStatusIndicatorMapBottomMargin = 2;

// With their symbol (see lv_symbol_def.h), for the alignment
constexpr std::array<std::pair<IndicatorType, uint32_t>, 3> kStatusIndicators = {{
    {IndicatorType::kPaused, 0xf04c},
    {IndicatorType::kWifi, 0xf1eb},
    {IndicatorType::kBluetooth, 0xf293},
}};
// The warning symbol, which the status icons are right aligned with
constexpr uint32_t kWarningSymbol = 0xf071;

// The visible part of a glyph, relative to the label x position
std::pair<int32_t, int32_t>
GetGlyphLeftRight(const lv_font_t* font, uint32_t letter)
{
    lv_font_glyph_dsc_t dsc {};

    lv_font_get_glyph_dsc(font, &dsc, letter, 0);

    return {dsc.ofs_x, dsc.ofs_x + dsc.box_w};
}

constexpr auto kDisplayIsRotated = hal::GetDisplayRotation() != hal::Rotation::k0;

// Slides are paced by Flip(), which waits for vsync. This is for displays where it doesn't, and
// short enough to not miss the next vsync otherwise
constexpr uint32_t kMinSlideFrameTimeMs = 5;

// Full frames. The second is optional
void
SetLvglBuffers(lv_display_t* display, uint16_t* first, uint16_t* second)
{
    lv_display_set_buffers(display,
                           first,
                           second,
                           sizeof(uint16_t) * hal::GetDisplayExtents().width *
                               hal::GetDisplayExtents().height,
                           lv_display_render_mode_t::LV_DISPLAY_RENDER_MODE_FULL);
}

} // namespace


UserInterface::IndicatorBase::IndicatorBase(UserInterface& parent,
                                            const Point& position,
                                            const lv_font_t* font)
    : m_parent(parent)
    , m_indicator_label(lv_label_create(lv_layer_top()))
{

    lv_obj_set_style_text_font(m_indicator_label, font ? font : &radbuzz_symbols_40, LV_PART_MAIN);
    lv_label_set_recolor(m_indicator_label, true);
    lv_label_set_text(m_indicator_label, "");

    lv_obj_set_pos(m_indicator_label, position.x, position.y);
}

UserInterface::UserInterface(hal::IDisplay& display,
                             hal::IBlitter& blitter,
                             std::unique_ptr<hal::IPm::ILock> pm_lock,
                             hal::IInput& input,
                             OtaUpdater& ota_updater,
                             ApplicationState& state,
                             PostOffice<MSG::AllMessages>& post_office,
                             TileCache& tile_cache,
                             TripComputer& trip_computer)
    : m_display(display)
    , m_blitter(blitter)
    , m_pm_lock(std::move(pm_lock))
    , m_input(input)
    , m_ota_updater(ota_updater)
    , m_state(state)
    , m_post_office(post_office)
    , m_tile_cache(tile_cache)
    , m_trip_computer(trip_computer)
    , m_state_cache(m_state)
{
    // Probably should listen to a few others, but many are bulk-updated.
    m_state_listener = m_state.AttachListener<AS::pixel_position,
                                              AS::battery::soc,
                                              AS::odometer,
                                              AS::bluetooth::connected,
                                              AS::wifi::connected,
                                              AS::wifi::connected_ssid,
                                              AS::traccar::upload_active,
                                              AS::speed,
                                              AS::trip::duration,
                                              AS::navigation,
                                              AS::is_moving,
                                              AS::wh_consumed,
                                              AS::wh_regenerated,
                                              AS::call_ongoing,
                                              AS::clock>(GetNotifier());
    m_mailbox = m_post_office.Subscribe<MSG::incoming_call,
                                        MSG::tile_loaded,
                                        MSG::call_ended,
                                        MSG::call_started,
                                        MSG::dismiss_message,
                                        MSG::message,
                                        MSG::show_about,
                                        MSG::wifi_scan_result>(GetNotifier());

    // Context: Interrupt/anoteher thread
    m_input_listener = m_input.AttachListener([this](auto event) {
        m_input_queue.push(event);
        Awake();
    });
}

UserInterface::~UserInterface() = default;

void
UserInterface::OnStartup()
{
    assert(m_lvgl_display == nullptr);

    lv_init();
    lv_tick_set_cb(os::GetTimeStampRaw);

    m_lvgl_display =
        lv_display_create(hal::GetDisplayExtents().width, hal::GetDisplayExtents().height);

    // The radbuzz font for widgets without an explicit font (e.g., the menu), instead of the
    // ASCII-only Montserrat from LV_FONT_DEFAULT. A copy, to fall back to the symbols (e.g.,
    // LV_SYMBOL_LEFT) like Montserrat has. Same colors as the default theme
    m_theme_font = radbuzz_font_22;
    m_theme_font.fallback = &radbuzz_symbols_22;
    lv_display_set_theme(m_lvgl_display,
                         lv_theme_default_init(m_lvgl_display,
                                               lv_palette_main(LV_PALETTE_BLUE),
                                               lv_palette_main(LV_PALETTE_RED),
                                               LV_THEME_DEFAULT_DARK,
                                               &m_theme_font));
    // The top layer (for modals) is created with the display, i.e., with the LV_FONT_DEFAULT
    // theme. Its children inherit the font
    lv_obj_set_style_text_font(lv_layer_top(), &m_theme_font, LV_PART_MAIN);
    // LVGL fills the (opaque) bottom layer when no object covers the screen. The map screen
    // is transparent but blits over the whole framebuffer, so skip that full-screen fill. Note
    // that lv_display_set_color_format() makes the bottom layer opaque again
    lv_obj_set_style_bg_opa(
        lv_display_get_layer_bottom(m_lvgl_display), LV_OPA_TRANSP, LV_PART_MAIN);

    auto f1 = m_display.GetFrameBuffer(hal::IDisplay::Owner::kSoftware);
    auto f2 = m_display.GetFrameBuffer(hal::IDisplay::Owner::kHardware);
    auto f_rotate = m_display.GetFrameBuffer(hal::IDisplay::Owner::kRotationBuffer);

    // With rotation, LVGL renders into the rotation buffer, which is then rotated straight
    // into the display back buffer on flush. Without rotation, LVGL renders directly
    // into the display frame buffers.
    if constexpr (kDisplayIsRotated)
    {
        m_extra_render_buffer = std::make_unique<SingleColorImage>(hal::GetDisplayExtents().width,
                                                                   hal::GetDisplayExtents().height,
                                                                   sizeof(uint16_t),
                                                                   0x0000);
        m_render_buffers = {f_rotate, m_extra_render_buffer->WritableData16()};
        SetLvglBuffers(m_lvgl_display, m_render_buffers[0], nullptr);
    }
    else
    {
        SetLvglBuffers(m_lvgl_display, f1, f2);
    }
    lv_display_set_user_data(m_lvgl_display, this);
    lv_display_set_flush_cb(
        m_lvgl_display,
        [](lv_display_t* display, const lv_area_t* area [[maybe_unused]], uint8_t* px_map) {
            if (lv_display_flush_is_last(display))
            {
                static_cast<UserInterface*>(lv_display_get_user_data(display))
                    ->OnFrameRendered(reinterpret_cast<uint16_t*>(px_map));
            }
            lv_display_flush_ready(display);
        });

    m_lvgl_input_dev = lv_indev_create();
    lv_indev_set_mode(m_lvgl_input_dev, LV_INDEV_MODE_EVENT);
    lv_indev_set_type(m_lvgl_input_dev, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_user_data(m_lvgl_input_dev, this);
    lv_indev_set_read_cb(m_lvgl_input_dev, [](lv_indev_t* indev, lv_indev_data_t* data) {
        auto p = static_cast<UserInterface*>(lv_indev_get_user_data(indev));

        data->state = p->m_button_state;
        data->enc_diff = p->m_enc_diff;
    });

    m_lvgl_touch_input_dev = lv_indev_create();
    lv_indev_set_mode(m_lvgl_touch_input_dev, LV_INDEV_MODE_EVENT);
    lv_indev_set_type(m_lvgl_touch_input_dev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_user_data(m_lvgl_touch_input_dev, this);
    lv_indev_set_read_cb(m_lvgl_touch_input_dev, [](lv_indev_t* indev, lv_indev_data_t* data) {
        auto p = static_cast<UserInterface*>(lv_indev_get_user_data(indev));

        data->state = p->m_touch_state;
        data->point = p->m_touch_point;
    });
    // Sent to the indev regardless of which object is touched
    lv_indev_add_event_cb(
        m_lvgl_touch_input_dev,
        [](lv_event_t* e) {
            static_cast<UserInterface*>(lv_event_get_user_data(e))->OnTouchShortClick();
        },
        LV_EVENT_SHORT_CLICKED,
        this);

    m_map_screen = std::make_unique<MapScreen>(*this, m_tile_cache, kDefaultZoom);
    m_trip_meter_screen = std::make_unique<TripMeterScreen>(*this);
    m_speedometer_only_screen = std::make_unique<SpeedometerOnlyScreen>(*this);
    m_settings_menu_screen = std::make_unique<SettingsMenuScreen>(*this);
    m_incoming_call_screen = std::make_unique<IncomingCallScreen>(*this);
    m_ota_update_screen = std::make_unique<OtaUpdateScreen>(*this);

    m_screens = {m_map_screen.get(),
                 m_trip_meter_screen.get(),
                 m_speedometer_only_screen.get(),
                 m_settings_menu_screen.get(),
                 m_ota_update_screen.get()};

    // Keep this widget above any active screen (map, trip meter, settings, ...).
    // Widgets on the top layer partly extend outside the screen (to hide rounded corners), which
    // would otherwise make the top layer scrollable, and move all of them when dragging
    lv_obj_set_scrollable(lv_layer_top(), false);

    m_digital_speedometer = std::make_unique<DigitalSpeedometerWidget>(lv_layer_top());

    // Below the side pane, which hides the left corners when moved next to it
    m_navigation = std::make_unique<NavigationWidget>(lv_layer_top());

    m_clock = std::make_unique<ClockWidget>(lv_layer_top());

    // After the speedometer, which is partly hidden below it when the pane is shown. Before the
    // indicators, so that they are drawn on top of it
    m_side_pane = std::make_unique<SidePane>(lv_layer_top(), [this](uint32_t id) {
        m_post_office.Send<MSG::user_dismissed_message>({id});
    });

    // The battery icon is at the top right, and the rest in a column to the right. Warnings are
    // large and at the top of the column, the status icons small, at the bottom
    constexpr auto kIndicatorRowSpacing = 46;
    auto indicator_row_y = DigitalSpeedometerWidget::kBoxDimensions - 46;


    m_indicators.resize(std::to_underlying(IndicatorType::kValueCount));
    m_indicators[IndicatorType::kBattery] = std::make_unique<BatteryIndicator>(
        *this,
        Point {hal::GetDisplayExtents().width - DigitalSpeedometerWidget::kBoxDimensions - 72, 0});

    // In the middle of the left edge, which is free on all screens (and where the side pane with
    // the messages appears). Not at the top middle, where the clock is
    constexpr auto kCallIndicatorX = 8;
    auto& call_indicator = m_indicators[IndicatorType::kCallOngoing];
    call_indicator = std::make_unique<CallIndicator>(*this, Point {0, 0});
    lv_obj_align(call_indicator->m_indicator_label, LV_ALIGN_LEFT_MID, kCallIndicatorX, 0);

    m_indicators[IndicatorType::kOverheated] = std::make_unique<OverheatedIndicator>(
        *this, Point {kIndicatorColumn, indicator_row_y += kIndicatorRowSpacing});
    m_indicators[IndicatorType::kHome] = std::make_unique<HomeIndicator>(
        *this, Point {kIndicatorColumn, indicator_row_y += kIndicatorRowSpacing});
    m_indicators[IndicatorType::kGpsLost] = std::make_unique<GpsLostIndicator>(
        *this, Point {kIndicatorColumn, indicator_row_y += kIndicatorRowSpacing});

    m_indicators[IndicatorType::kPaused] =
        std::make_unique<PausedIndicator>(*this, Point {kIndicatorColumn, 0});
    m_indicators[IndicatorType::kWifi] =
        std::make_unique<WifiIndicator>(*this, m_state, Point {kIndicatorColumn, 0});
    m_indicators[IndicatorType::kBluetooth] =
        std::make_unique<BluetoothIndicator>(*this, Point {kIndicatorColumn, 0});

    // Right aligned with the large icons: the widest (wifi), with the others centered on it.
    // Placed vertically by PlaceStatusIndicators()
    int32_t widest = 0;
    for (auto [type, symbol] : kStatusIndicators)
    {
        auto [left, right] = GetGlyphLeftRight(&radbuzz_symbols_22, symbol);
        widest = std::max(widest, right - left);
    }
    const auto status_indicator_center =
        kIndicatorColumn + GetGlyphLeftRight(&radbuzz_symbols_40, kWarningSymbol).second -
        widest / 2;
    for (auto [type, symbol] : kStatusIndicators)
    {
        auto [left, right] = GetGlyphLeftRight(&radbuzz_symbols_22, symbol);
        lv_obj_set_x(m_indicators[type]->m_indicator_label,
                     status_indicator_center - (left + right) / 2);
    }

    ActivateScreen(*m_speedometer_only_screen);
    ResetTrip();

    // Allow placing the objects first, so delay a bit
    m_show_help_timer = StartTimer(10ms, [this]() {
        if (m_state.Get<AS::configuration::show_speech_bubbles>())
        {
            ShowHelp();
        }

        return std::nullopt;
    });

    m_show_all_indicators_timer = StartTimer(3s, [this]() {
        HideHelp();
        UpdateSidePane();

        return std::nullopt;
    });

    // An updated application is rolled back on the next reset unless this is sent. Ignored if
    // it's not newly updated
    m_application_valid_timer = StartTimer(kApplicationValidTime, [this]() {
        m_post_office.Send<MSG::application_is_valid>();

        return std::nullopt;
    });
}

void
UserInterface::SetHelp(bool on)
{
    for (auto& screen : m_screens)
    {
        screen->SetHelp(on);
    }

    if (!on)
    {
        m_explanatory_bubbles.clear();
        return;
    }

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kCallOngoing]->m_indicator_label,
                                       SpeechBubble::Direction::kRight,
                                       "Call ongoing /\nunread messages"));

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kOverheated]->m_indicator_label,
                                       SpeechBubble::Direction::kLeft,
                                       "Controller/battery overheat warning"));

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kHome]->m_indicator_label,
                                       SpeechBubble::Direction::kLeft,
                                       "Home range warning"));

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kGpsLost]->m_indicator_label,
                                       SpeechBubble::Direction::kLeft,
                                       "GPS lost warning"));
    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kPaused]->m_indicator_label,
                                       SpeechBubble::Direction::kLeft,
                                       "Stationary, trip paused"));

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_indicators[IndicatorType::kBluetooth]->m_indicator_label,
                                       SpeechBubble::Direction::kLeft,
                                       "Bluetooth navigation\nconnected"));

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_digital_speedometer->m_boxes[1],
                                       SpeechBubble::Direction::kLeft,
                                       "Trip distance and\ntime"));


    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_digital_speedometer->m_boxes[0],
                                       SpeechBubble::Direction::kRight,
                                       "Speedometer (km/h),\nGPS speed (small)"));
}


void
UserInterface::OnFrameRendered(uint16_t* frame)
{
    DrawPowerBar(frame);

    if constexpr (kDisplayIsRotated)
    {
        if (m_pending_slide)
        {
            // Shown by the slide instead
            m_slide.emplace(*m_pending_slide, m_render_buffers[1], frame, os::GetTimeStampRaw());
            m_pending_slide = std::nullopt;
            return;
        }

        const auto blit = CreatePanelBlit(frame,
                                          m_display.GetFrameBuffer(hal::IDisplay::Owner::kSoftware),
                                          0,
                                          hal::GetDisplayExtents().height);
        Present({&blit, 1});
    }
    else
    {
        m_display.Flip();
    }
}

void
UserInterface::Present(std::span<const hal::BlitOperation> blits)
{
    m_blitter.BlitOperations(blits);
    m_blitter.WaitForBlitsDone();
    m_display.Flip();
}

void
UserInterface::PrepareSlide(Transition transition)
{
    if constexpr (!kDisplayIsRotated)
    {
        // LVGL renders directly to the display, so there's no old frame to keep
        return;
    }

    if (transition == Transition::kNone)
    {
        m_pending_slide = std::nullopt;
        return;
    }

    // If switching again before rendering, the old screen is still the one to slide from
    if (!m_pending_slide)
    {
        std::swap(m_render_buffers[0], m_render_buffers[1]);
        SetLvglBuffers(m_lvgl_display, m_render_buffers[0], nullptr);
    }

    m_pending_slide = transition == Transition::kNext ? ScreenSlide::Direction::kUp
                                                      : ScreenSlide::Direction::kDown;
}

milliseconds
UserInterface::StepSlide()
{
    const auto now = os::GetTimeStampRaw();
    const auto done = m_slide->IsDone(now);

    // Flip() swaps buffers, so look up the current back buffer every time
    const auto blits =
        m_slide->GetBlits(now, m_display.GetFrameBuffer(hal::IDisplay::Owner::kSoftware));
    Present({blits.data(), blits.size()});

    if (done)
    {
        m_slide = std::nullopt;
        return 0ms;
    }

    const auto elapsed = os::GetTimeStampRaw() - now;

    return milliseconds(kMinSlideFrameTimeMs - std::min(elapsed, kMinSlideFrameTimeMs));
}

// Tesla style gray + black / green power bar
void
UserInterface::DrawPowerBar(uint16_t* dst)
{
    const auto kBackgroundColor = lv_color_to_u16(lv_color_make(100, 100, 100));
    const auto kShadowColor = lv_color_to_u16(lv_color_make(135, 135, 135));
    const auto kPositivePowerColor = lv_color_to_u16(lv_color_black());
    const auto kNegativePowerColor = lv_color_to_u16(lv_palette_main(LV_PALETTE_GREEN));

    auto height = hal::GetDisplayExtents().height;
    auto y_start = 0;
    // Above the navigation description box
    if (m_current_screen && m_current_screen->ShowsNavigation() &&
        m_state.Get<AS::navigation::active>())
    {
        height -= NavigationWidget::kDescriptionBoxHeight;
    }
    if (OnMapScreen())
    {
        // The distance box is only shown on the map, and not together with the side pane
        if (!SidePaneShown())
        {
            y_start = DigitalSpeedometerWidget::kBoxDimensions;
        }
    }

    const int pixels_at_max_power = height / 2;

    const auto watts_signed = static_cast<int16_t>(m_state.Get<AS::current_power_w>());
    const int abs_watts = std::abs(watts_signed);
    const int max_watts =
        std::max(1, static_cast<int>(m_state.Get<AS::configuration::max_watts>()));
    const int power_bar_size = (abs_watts * pixels_at_max_power) / max_watts;
    const int clamped_power_bar_size = std::min(power_bar_size, pixels_at_max_power);

    Point from {hal::GetDisplayExtents().width - kPowerBarWidth,
                hal::GetDisplayExtents().height / 2 - clamped_power_bar_size};


    auto bar_color = kPositivePowerColor;
    if (watts_signed < 0)
    {
        bar_color = kNegativePowerColor;
    }

    const auto canvas =
        painter::Canvas {dst, hal::GetDisplayExtents().width, hal::GetDisplayExtents().height};

    painter::DrawClippedVerticalLine<Point, kPowerBarWidth>(
        canvas,
        {hal::GetDisplayExtents().width - kPowerBarWidth, y_start},
        height,
        kBackgroundColor);
    // Shadow line to make it more clear
    painter::DrawClippedVerticalLine<Point, 1>(
        canvas,
        {hal::GetDisplayExtents().width - kPowerBarWidth - 1, y_start},
        height,
        kShadowColor);
    painter::DrawClippedVerticalLine<Point, kPowerBarWidth>(canvas, from, height / 2, bar_color);
}


void
UserInterface::ResetTrip()
{
    m_post_office.Send<MSG::reset_trip>();


    // These are only in the user interface
    m_current_trip_start = {
        m_state.Get<AS::wh_consumed>(),
        m_state.Get<AS::wh_regenerated>(),
    };
}

std::optional<milliseconds>
UserInterface::OnActivation()
{
    if (m_slide)
    {
        // Input and messages are handled afterwards
        auto max_power = m_pm_lock->FullPower();

        return StepSlide();
    }

    m_mailbox->Collect()
        .On<MSG::incoming_call>([this](auto call) { ShowIncomingCall(*call); })
        .On<MSG::call_ended>([this](auto) { HideIncomingCall(); })
        // Answered on the phone (or here, and then already hidden)
        .On<MSG::call_started>([this](auto) { HideIncomingCall(); })
        .On<MSG::dismiss_message>([this](auto msg) { DismissMessage(*msg); })
        .On<MSG::message>([this](auto msg) { ShowMessage(*msg); })
        .On<MSG::show_about>([this](auto) { ShowAbout(); })
        .On<MSG::wifi_scan_result>([this](auto result) {
            // Only used by the wifi page in the menu
            if (OnMenuScreen())
            {
                static_cast<SettingsMenuScreen&>(*m_settings_menu_screen).OnWifiScanResult(*result);
            }
        });
    UpdateSidePane();

    auto& co = m_state_cache.Pull();
    if (co.IsChanged<AS::pixel_position>())
    {
        m_distance_home_meters = MetersBetweenPoints(
            *m_state.Get<AS::configuration::home_position>(), co.Get<AS::pixel_position>());
    }

    Input::Event input_event;

    while (m_input_queue.pop(input_event))
    {
        auto event = input_event.type;
        // Before the event, since a touch might dismiss it
        const auto side_pane_shown = m_side_pane->IsShown();

        m_enc_diff = 0;

        switch (event)
        {
        case hal::IInput::EventType::kButtonDown:
            m_button_state = LV_INDEV_STATE_PRESSED;
            break;
        case hal::IInput::EventType::kButtonUp:
            m_button_state = LV_INDEV_STATE_RELEASED;
            break;
        case hal::IInput::EventType::kLeft:
            m_enc_diff = -1;
            break;
        case hal::IInput::EventType::kRight:
            m_enc_diff = 1;
            break;

        case hal::IInput::EventType::kTouchDown:
        case hal::IInput::EventType::kTouchMove:
            m_touch_state = LV_INDEV_STATE_PRESSED;
            m_touch_point = {
                static_cast<int32_t>(input_event.x),
                static_cast<int32_t>(input_event.y),
            };
            lv_indev_read(m_lvgl_touch_input_dev);
            break;
        case hal::IInput::EventType::kTouchUp:
            m_touch_state = LV_INDEV_STATE_RELEASED;
            m_touch_point = {
                static_cast<int32_t>(input_event.x),
                static_cast<int32_t>(input_event.y),
            };
            lv_indev_read(m_lvgl_touch_input_dev);
            break;
        default:
            break;
        }

        const auto is_touch = event == hal::IInput::EventType::kTouchDown ||
                              event == hal::IInput::EventType::kTouchMove ||
                              event == hal::IInput::EventType::kTouchUp;

        if (m_message_box && m_message_box->IsOpen() && !is_touch)
        {
            // The encoder controls the message box (touch is handled by the modal LVGL object)
            lv_indev_read(m_lvgl_input_dev);
        }
        else if (side_pane_shown && !is_touch)
        {
            // The encoder controls the side pane
            m_side_pane->HandleInput(input_event);
        }
        else if (side_pane_shown && m_side_pane->Contains(input_event.x, input_event.y))
        {
            // Touch on the side pane is handled by LVGL
        }
        else
        {
            m_current_screen->HandleInput(input_event);
        }

        if (auto tap = std::exchange(m_double_tap_event, std::nullopt))
        {
            const auto on_main_screen =
                OnMapScreen() || OnTripMeterScreen() || OnSpeedometerScreen();
            const auto message_box_open = m_message_box && m_message_box->IsOpen();
            const auto on_side_pane =
                side_pane_shown && m_side_pane->Contains(input_event.x, input_event.y);

            if (on_main_screen && !message_box_open && !on_side_pane)
            {
                m_current_screen->HandleInput({*tap, input_event.x, input_event.y});
            }
        }
    }
    UpdateSidePane();

    if (m_message_box && !m_message_box->IsOpen())
    {
        m_message_box = nullptr;
    }

    auto max_power = m_pm_lock->FullPower();

    m_current_screen->Update();
    m_current_screen->UpdateHelp();

    // The distance box is hidden, and the speedometer moved right, when the side pane is shown
    const auto side_pane_shown = SidePaneShown();
    m_digital_speedometer->Update(m_state,
                                  !OnSpeedometerScreen(),
                                  OnMapScreen() && !side_pane_shown,
                                  side_pane_shown ? SidePane::kWidth : 0);
    m_navigation->Update(
        m_state, m_current_screen->ShowsNavigation(), side_pane_shown ? SidePane::kWidth : 0);
    m_clock->Update(m_state, OnMapScreen() || OnSpeedometerScreen());
    PlaceStatusIndicators();
    for (auto& indicator : m_indicators)
    {
        indicator->Update(m_state);
    }

    // Like in automobiles, show all indicators at startup
    if (!m_show_all_indicators_timer->IsExpired())
    {
        for (auto& indicator : m_indicators)
        {
            indicator->ForceShow();
        }
    }

    // Show help, if it's active
    for (auto& bubble : m_explanatory_bubbles)
    {
        bubble->Update();
    }

    if (auto time_before = os::GetTimeStampRaw(); m_next_redraw_time > time_before)
    {
        // Wait for the next redraw
        return milliseconds(m_next_redraw_time - time_before);
    }
    auto delay = lv_timer_handler();
    m_next_redraw_time = os::GetTimeStampRaw() + delay;

    if (m_slide)
    {
        // Just started
        return 0ms;
    }

    if (lv_display_get_screen_loading(m_lvgl_display) ||
        // Half a second of activity on input (for animations)
        lv_display_get_inactive_time(m_lvgl_display) < 500)
    {
        return milliseconds(delay);
    }

    return std::nullopt;
}

void
UserInterface::ShowIncomingCall(const MSG::incoming_call& call)
{
    auto call_screen = static_cast<IncomingCallScreen*>(m_incoming_call_screen.get());

    call_screen->SetCaller(call);
    if (m_current_screen == call_screen)
    {
        // Already shown, just update the caller
        return;
    }

    // The call takes over the encoder, so close any message box
    m_message_box = nullptr;

    m_screen_before_call = m_current_screen;
    ActivateScreen(*call_screen, Transition::kNone, true);
}

void
UserInterface::PlaceStatusIndicators()
{
    auto y = kStatusIndicatorTopY;

    // At the bottom of the map, more natural there. Above the navigation description box if shown
    if (OnMapScreen())
    {
        auto bottom = hal::GetDisplayExtents().height - kStatusIndicatorMapBottomMargin;
        if (m_state.Get<AS::navigation::active>())
        {
            bottom -= NavigationWidget::kDescriptionBoxHeight;
        }

        y = bottom - (kStatusIndicators.size() - 1) * kStatusIndicatorRowSpacing -
            lv_font_get_line_height(&radbuzz_symbols_22);
    }

    for (auto [type, symbol] : kStatusIndicators)
    {
        lv_obj_set_y(m_indicators[type]->m_indicator_label, y);
        y += kStatusIndicatorRowSpacing;
    }
}

void
UserInterface::UpdateSidePane()
{
    m_side_pane->SetSuppressed(OnCallScreen() || OnMenuScreen() || m_state.Get<AS::is_moving>());
}

void
UserInterface::OnTouchShortClick()
{
    lv_point_t point;
    lv_indev_get_point(m_lvgl_touch_input_dev, &point);

    // Not LVGL's double click detection, since it requires both taps within a few pixels
    if (auto event = m_double_tap_detector.OnTap(point.x, point.y, lv_tick_get()))
    {
        m_double_tap_event = event;
    }
}

bool
UserInterface::SidePaneShown() const
{
    return m_side_pane->IsShown();
}

void
UserInterface::HideIncomingCall()
{
    // Already left (e.g., declined here, and this is the phone confirming it)
    if (m_current_screen != m_incoming_call_screen.get())
    {
        return;
    }

    EndIncomingCall();
}

void
UserInterface::EndIncomingCall()
{
    auto previous = m_screen_before_call ? m_screen_before_call : m_speedometer_only_screen.get();

    m_screen_before_call = nullptr;
    ActivateScreen(*previous, Transition::kNone, true);
}

void
UserInterface::DismissMessage(const MSG::dismiss_message& msg)
{
    m_side_pane->RemoveMessage(msg.id);
}

void
UserInterface::ShowMessage(const MSG::message& msg)
{
    m_side_pane->AddMessage({
        .id = msg.id,
        .source = msg.source,
        .title = msg.title,
        .body = msg.body,
    });
}


void
UserInterface::ShowMessageBox(const std::string& title,
                              const std::string& text,
                              std::vector<MessageBox::Button> buttons)
{
    // Close any open box first, so that the encoder group is restored in the right order
    m_message_box = nullptr;
    m_message_box = std::make_unique<MessageBox>(m_lvgl_input_dev, title, text, std::move(buttons));
}

void
UserInterface::ShowAbout()
{
    ShowMessageBox(fmt::format("Radbuzz {}", kSoftwareVersion),
                   "By Simon Kågström\n"
                   "\n"
                   "Maps © Thunderforest\n"
                   "Data © OpenStreetMap contributors",
                   {MessageBox::Button("OK")});
}

bool
UserInterface::ShowMessagesIcon() const
{
    return m_side_pane->HasMessages() && !m_side_pane->IsShown();
}
