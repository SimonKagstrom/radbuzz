#include "speedometer_only_screen.hh"

#include "map_screen.hh"
#include "navigation_widget.hh"
#include "radbuzz_font_120.h"
#include "radbuzz_font_22.h"
#include "radbuzz_font_40.h"
#include "radbuzz_numbers_font_16.h"
#include "side_pane.hh"
#include "time_string.hh"
#include "trip_utils.hh"
#include "ui_style.hh"

#include <fmt/format.h>
#include <radbuzz_weather_48.h>
#include <radbuzz_weather_48_symbols.hh>

constexpr auto kMaxHistogramBarHeight = 150;
constexpr auto kHistogramBarWidth = 58;
constexpr auto kHistogramBarSpacing = kHistogramBarWidth + 7;

constexpr auto kSpeedometerBoxY = 80;
// With the side pane: centered between the pane and the indicator icons (and vertically)
constexpr auto kSpeedometerBoxSidePaneXOffset =
    (SidePane::kWidth + kIndicatorColumn) / 2 - hal::GetDisplayExtents().width / 2;

constexpr Point kBatteryPosition {0, 4};
// Just right of the side pane
constexpr Point kBatterySidePanePosition {SidePane::kWidth + 8, 4};

// The bottom of the power/consumption descriptions, above the histogram
constexpr auto kPowerDescriptionBottom =
    hal::GetDisplayExtents().height - kMaxHistogramBarHeight - kPixelSize_radbuzz_font_40 - 16;
constexpr auto kPowerX = -110;

// The trip distance/time at the bottom right. When navigating, on a single line above the
// navigation description box, with the distance growing leftwards from the time
constexpr Point kTripDistancePosition {-20, -kPixelSize_radbuzz_font_40};
constexpr Point kTripTimePosition {-10, 0};
// Only moved up, above the navigation description box
constexpr Point kTripTimeNavigationPosition {kTripTimePosition.x,
                                             -NavigationWidget::kDescriptionBoxHeight - 4};
constexpr Point kTripDistanceNavigationOffset {-20, 0};
constexpr auto kConsumptionX = 80;

// Older weather isn't shown, e.g., when the phone has been disconnected for long
constexpr uint32_t kMaxWeatherAgeSeconds = 3 * 60 * 60;

namespace
{

// The icon, or nullptr if none
const char*
GetWeatherIcon(WeatherCondition condition, bool night)
{
    using namespace radbuzz_weather_48_symbols;

    switch (condition)
    {
    case WeatherCondition::kClear:
        return night ? kClearNight : kSunny;
    case WeatherCondition::kFewClouds:
        return night ? kPartlyCloudyNight : kPartlyCloudyDay;
    case WeatherCondition::kCloudy:
        return kCloud;
    case WeatherCondition::kOvercast:
        return kCloudyFilled;
    case WeatherCondition::kFog:
        return kFoggy;
    case WeatherCondition::kWindy:
        return kAir;
    case WeatherCondition::kDrizzle:
        return kRainyLight;
    case WeatherCondition::kRain:
        return kRainy;
    case WeatherCondition::kShowers:
        return kRainyHeavy;
    case WeatherCondition::kSleet:
        return kRainySnow;
    case WeatherCondition::kSnow:
        return kWeatherSnowy;
    case WeatherCondition::kThunderstorm:
        return kThunderstorm;
    case WeatherCondition::kUnknown:
    case WeatherCondition::kValueCount:
        break;
    }

    return nullptr;
}

// A flex container, sized after the contents
lv_obj_t*
CreateFlexContainer(lv_obj_t* parent, lv_flex_flow_t flow)
{
    auto obj = ui::CreateContainer(parent);

    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_clickable(obj, false);
    lv_obj_set_flex_flow(obj, flow);

    return obj;
}

// The top of the power/consumption datums
int32_t
PowerY()
{
    return kPowerDescriptionBottom - lv_font_get_line_height(&radbuzz_font_22);
}

} // namespace

SpeedometerOnlyScreen::Datum
SpeedometerOnlyScreen::CreateDatum(DatumAlignment alignment,
                                   const char* label_text,
                                   const char* value_text,
                                   const char* unit_text)
{
    Datum datum;

    const auto cross_alignment = alignment == DatumAlignment::kLeft     ? LV_FLEX_ALIGN_START
                                 : alignment == DatumAlignment::kCenter ? LV_FLEX_ALIGN_CENTER
                                                                        : LV_FLEX_ALIGN_END;

    // The description, with the value + unit under it
    datum.container = CreateFlexContainer(m_screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(datum.container, LV_FLEX_ALIGN_START, cross_alignment, cross_alignment);
    lv_obj_set_style_pad_row(datum.container, 4, LV_PART_MAIN);

    datum.description_label = ui::CreateLabel(datum.container, nullptr, label_text);

    // The bottom of the unit and value aligned
    auto value_row = CreateFlexContainer(datum.container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(value_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(value_row, 4, LV_PART_MAIN);

    // At least as wide as the initial text, and right aligned in that. Keeps the unit in place
    // for shorter values
    datum.value_label = ui::CreateLabel(value_row, &radbuzz_font_40, value_text);
    lv_obj_set_style_text_align(datum.value_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_update_layout(datum.value_label);
    lv_obj_set_style_min_width(
        datum.value_label, lv_obj_get_width(datum.value_label), LV_PART_MAIN);
    datum.value_unit_label = ui::CreateLabel(value_row, nullptr, unit_text);
    // Slightly above the bottom of the (larger) value font
    lv_obj_set_style_pad_bottom(datum.value_unit_label, 4, LV_PART_MAIN);

    return datum;
}

SpeedometerOnlyScreen::SpeedometerOnlyScreen(UserInterface& parent)
    : UserInterface::ScreenBase(parent, lv_obj_create(nullptr))
{
    const lv_color_t kBarColor = lv_color_make(128, 128, 128);

    ui::StyleScreen(m_screen);

    // The histogram (bars, labels and lines), so that it can be hidden as a whole. Covers the
    // screen, so that the alignments are the same as for the screen
    m_histogram = ui::CreateContainer(m_screen);
    lv_obj_set_size(m_histogram, hal::GetDisplayExtents().width, hal::GetDisplayExtents().height);
    lv_obj_set_pos(m_histogram, 0, 0);
    lv_obj_set_scrollable(m_histogram, false);
    // Let touch (swipes) through to the screen
    lv_obj_set_clickable(m_histogram, false);

    // Callback to draw histogram lines on the background (not called when hidden)
    lv_obj_add_event_cb(
        m_histogram,
        [](lv_event_t* e) {
            auto* self = static_cast<SpeedometerOnlyScreen*>(lv_event_get_user_data(e));
            auto* layer = lv_event_get_layer(e);

            self->DrawHistogramLines(layer);
        },
        LV_EVENT_DRAW_MAIN,
        this);

    // Recent power averages
    for (auto i = 0; i < TripComputer::kNumberOfRecentEntries; ++i)
    {
        auto bar = lv_obj_create(m_histogram);
        lv_obj_set_size(bar, kHistogramBarWidth, 0);
        lv_obj_set_style_bg_color(bar, kBarColor, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
        lv_obj_set_scrollable(bar, false);

        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, i * kHistogramBarSpacing, 0);

        m_recent_entry_bars.push_back(bar);
    }

    m_current_histogram_bar_label = ui::CreateLabel(m_histogram, nullptr, "•");
    lv_obj_set_style_text_align(m_current_histogram_bar_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    for (auto i = 0u; i < m_recent_entry_labels.size(); ++i)
    {
        for (auto label : {&m_recent_entry_labels[i], &m_recent_entry_horizontal_labels[i]})
        {
            *label = ui::CreateLabel(m_histogram, &radbuzz_numbers_font_16);
            lv_obj_set_style_text_align(*label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
        }
    }
    lv_obj_align(
        m_recent_entry_labels[0], LV_ALIGN_BOTTOM_LEFT, 0, -kMaxHistogramBarHeight / 2 - 2);
    lv_obj_align(m_recent_entry_labels[1], LV_ALIGN_BOTTOM_LEFT, 0, -kMaxHistogramBarHeight - 2);

    lv_obj_align(m_recent_entry_horizontal_labels[0], LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_align(m_recent_entry_horizontal_labels[1],
                 LV_ALIGN_BOTTOM_LEFT,
                 kHistogramBarSpacing * TripComputer::kNumberOfRecentEntries / 2,
                 0);

    lv_label_set_text(m_recent_entry_labels[0], "1800W");
    lv_label_set_text(m_recent_entry_labels[1], "1800W");

    // Big speedometer in the center of the screen
    constexpr int kCornerClipPx = 16;
    constexpr int kPaneCornerRadius = 18;

    m_speedometer_box = ui::CreatePane(m_screen, kPaneCornerRadius);
    lv_obj_set_size(m_speedometer_box, 304 + kCornerClipPx, 128 + 32);

    // The small labels are aligned once, to the sizes of the placeholder texts
    m_speedometer_label =
        ui::CreateLabel(m_speedometer_box, &radbuzz_font_120, ui::kLvglPlaceholderText);
    lv_obj_align(m_speedometer_label, LV_ALIGN_CENTER, -16, 0);

    m_small_speedometer_label =
        ui::CreateLabel(m_speedometer_box, nullptr, ui::kLvglPlaceholderText);
    lv_obj_align_to(
        m_small_speedometer_label, m_speedometer_label, LV_ALIGN_OUT_BOTTOM_MID, 16, 10);
    lv_label_set_text(m_small_speedometer_label, "19");

    m_speedometer_unit_label = ui::CreateLabel(m_speedometer_box, nullptr, "km/h");
    lv_obj_align_to(m_speedometer_unit_label, m_speedometer_label, LV_ALIGN_OUT_RIGHT_BOTTOM, 0, 0);
    lv_obj_set_style_text_align(m_speedometer_unit_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);

    m_small_speedometer_unit_label =
        ui::CreateLabel(m_speedometer_box, nullptr, ui::kLvglPlaceholderText);
    lv_obj_align_to(
        m_small_speedometer_unit_label, m_speedometer_unit_label, LV_ALIGN_OUT_BOTTOM_RIGHT, 4, 10);
    lv_label_set_text(m_small_speedometer_unit_label, "GPS");
    lv_obj_set_style_text_align(m_small_speedometer_unit_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);


    m_battery = CreateDatum(DatumAlignment::kLeft, "Battery", "100", "%");
    m_range = CreateDatum(DatumAlignment::kLeft, "Range", "999", "km");
    m_range.Align(LV_ALIGN_TOP_LEFT,
                  {0, kPixelSize_radbuzz_font_40 + kPixelSize_radbuzz_font_22 + 10});

    // As wide as the range, to align the units
    m_weather = CreateDatum(DatumAlignment::kLeft, "", "-99", "°C");
    lv_obj_set_style_text_font(m_weather.description_label, &radbuzz_weather_48, LV_PART_MAIN);
    lv_obj_set_style_pad_row(m_weather.container, 0, LV_PART_MAIN);
    m_weather.AlignTo(m_range.container, LV_ALIGN_OUT_BOTTOM_LEFT, {0, 4});

    m_temperature =
        CreateDatum(DatumAlignment::kRight, "Controller/Motor/BMS/Cell", "0/0/0/0", "°C");
    m_temperature.Align(LV_ALIGN_TOP_RIGHT, {-16, 4});

    // Align both these to the longest realistic distance
    constexpr auto kMaxGoodLookingDistance = "99.9";
    m_trip_distance = CreateDatum(DatumAlignment::kRight, "Trip", kMaxGoodLookingDistance, "m");
    // "Trip" is only shown here when navigating, the trip distance has it otherwise
    m_trip_time = CreateDatum(DatumAlignment::kRight, "Trip", kMaxGoodLookingDistance, "");
    // At the same x as when it's above the trip distance, so that it only moves vertically
    lv_obj_set_style_translate_x(
        m_trip_time.description_label, kTripDistancePosition.x - kTripTimePosition.x, LV_PART_MAIN);

    m_power = CreateDatum(DatumAlignment::kCenter, "Power", "1800", "W");
    m_consumption = CreateDatum(DatumAlignment::kCenter, "Consumption", "18.9", "Wh/km");
    m_consumption.Align(LV_ALIGN_TOP_MID, {kConsumptionX, PowerY()});

    // The battery, power, speedometer and trip are moved with the side pane and navigation
    Layout(false, false);
}

void
SpeedometerOnlyScreen::Update()
{
    if (m_parent.m_state.Get<AS::gps::status>() == GpsStatus::kPositionValid)
    {
        lv_label_set_text(
            m_small_speedometer_label,
            fmt::format("{}", m_parent.m_state.Get<AS::gps::position>()->speed).c_str());
    }
    else
    {
        lv_label_set_text(m_small_speedometer_label, "--");
    }

    lv_label_set_text(m_speedometer_label,
                      fmt::format("{}", m_parent.m_state.Get<AS::speed>()).c_str());

    lv_label_set_text(m_battery.value_label,
                      fmt::format("{}", m_parent.m_state.Get<AS::battery::soc>()).c_str());

    const auto show_gps_speed = m_parent.m_state.Get<AS::configuration::show_gps_speed>();
    lv_obj_set_hidden(m_small_speedometer_label, !show_gps_speed);
    lv_obj_set_hidden(m_small_speedometer_unit_label, !show_gps_speed);

    std::string temperature_text = "Controller";
    std::string temperature_value_text =
        fmt::format("{}", m_parent.m_state.Get<AS::controller_temperature>());

    if (m_parent.m_state.Get<AS::motor_temperature>() != 0)
    {
        temperature_text += "/Motor";
        temperature_value_text +=
            "/" + std::to_string(m_parent.m_state.Get<AS::motor_temperature>());
    }
    if (auto bms = m_parent.m_state.Get<AS::bms_data>(); bms->valid)
    {
        temperature_text += "/BMS/Cell";
        temperature_value_text += "/" + std::to_string(bms->bms_temperature) + "/" +
                                  std::to_string(bms->highest_cell_temp);
    }

    lv_label_set_text(m_temperature.description_label, temperature_text.c_str());
    lv_label_set_text(m_temperature.value_label, temperature_value_text.c_str());

    auto power = m_parent.m_state.Get<AS::current_power_w>();
    std::string power_text;

    if (power < 1000)
    {
        power_text = fmt::format("{}", power);
        lv_label_set_text(m_power.value_unit_label, "W");
    }
    else
    {
        power_text = fmt::format("{:.1f}", power / 1000.0f);
        lv_label_set_text(m_power.value_unit_label, "kW");
    }
    lv_label_set_text(m_power.value_label, power_text.c_str());

    lv_label_set_text(
        m_consumption.value_label,
        fmt::format("{:.1f}",
                    trip::AverageConsumption(m_parent.m_state, m_parent.m_current_trip_start))
            .c_str());

    lv_label_set_text(m_range.value_label,
                      fmt::format("{}", m_parent.m_state.Get<AS::estimated_range_km>()).c_str());

    auto trip_duration = m_parent.m_state.Get<AS::trip::duration>();
    std::string trip_time_text = SecondsToString(trip_duration);

    lv_label_set_text(m_trip_time.value_label, trip_time_text.c_str());

    std::string trip_value_text;
    auto trip_distance_m = m_parent.m_state.Get<AS::trip::distance>();

    if (trip_distance_m < 1000)
    {
        trip_value_text = fmt::format("{}", trip_distance_m);
        lv_label_set_text(m_trip_distance.value_unit_label, "m");
    }
    else
    {
        trip_value_text = fmt::format("{:.1f}", trip_distance_m / 1000.0f);
        lv_label_set_text(m_trip_distance.value_unit_label, "km");
    }
    lv_label_set_text(m_trip_distance.value_label, trip_value_text.c_str());


    const auto side_pane_shown = m_parent.SidePaneShown();
    const auto navigating = m_parent.m_state.Get<AS::navigation::active>();
    if (side_pane_shown != m_laid_out_for_side_pane || navigating != m_laid_out_for_navigation)
    {
        Layout(side_pane_shown, navigating);
    }
    UpdateWeather(side_pane_shown);

    auto recent_entries = m_parent.m_trip_computer.GetRecentEntries();
    debug_assert(recent_entries.size() == m_recent_entry_bars.size());

    const float max_watts = m_parent.m_state.Get<AS::configuration::max_watts>();
    const float max_consumption =
        m_parent.m_state.Get<AS::configuration::wh_per_km_for_range_estimation>() + 10;

    if (m_parent.m_state.Get<AS::configuration::histogram_mode>() == HistogramMode::kPower)
    {
        lv_label_set_text(m_recent_entry_labels[0],
                          fmt::format("{:4} W", static_cast<int>(max_watts / 2)).c_str());
        lv_label_set_text(m_recent_entry_labels[1],
                          fmt::format("{:4} W", static_cast<int>(max_watts)).c_str());

        for (size_t i = 0; i < m_recent_entry_bars.size(); ++i)
        {
            lv_obj_set_size(
                m_recent_entry_bars[i],
                kHistogramBarSpacing,
                static_cast<int>(recent_entries[i].power / max_watts * kMaxHistogramBarHeight));
        }

        lv_obj_align(
            m_current_histogram_bar_label,
            LV_ALIGN_BOTTOM_LEFT,
            kHistogramBarSpacing * (TripComputer::kNumberOfRecentEntries - 1) +
                kHistogramBarWidth / 2,
            -static_cast<int>(recent_entries.back().power / max_watts * kMaxHistogramBarHeight -
                              kPixelSize_radbuzz_font_22 / 2));
    }
    else
    {
        lv_label_set_text(m_recent_entry_labels[0],
                          fmt::format("{} Wh", static_cast<int>(max_consumption / 2)).c_str());
        lv_label_set_text(m_recent_entry_labels[1],
                          fmt::format("{} Wh", static_cast<int>(max_consumption)).c_str());

        for (size_t i = 0; i < m_recent_entry_bars.size(); ++i)
        {
            lv_obj_set_size(m_recent_entry_bars[i],
                            kHistogramBarSpacing,
                            static_cast<int>(recent_entries[i].average_consumption /
                                             max_consumption * kMaxHistogramBarHeight));
        }
    }

    const auto histogram_distance =
        m_parent.m_state.Get<AS::configuration::recent_power_distance>() *
        TripComputer::kNumberOfRecentEntries;

    lv_label_set_text(m_recent_entry_horizontal_labels[0],
                      fmt::format("-{} m", histogram_distance).c_str());

    lv_label_set_text(m_recent_entry_horizontal_labels[1],
                      fmt::format("-{} m", histogram_distance / 2).c_str());


    // Re-align the datums placed relative to other objects, since the values change size
    for (auto datum : {&m_battery,
                       &m_temperature,
                       &m_trip_distance,
                       &m_trip_time,
                       &m_range,
                       &m_power,
                       &m_consumption,
                       &m_weather})
    {
        datum->Refresh();
    }
}

void
SpeedometerOnlyScreen::UpdateWeather(bool side_pane_shown)
{
    const auto weather = m_parent.m_state.Get<AS::weather>();
    const auto utc = m_parent.m_state.Get<AS::clock>();

    // The clock can also have been set backwards since
    const auto is_recent =
        utc <= weather->updated || utc - weather->updated < kMaxWeatherAgeSeconds;
    const auto icon = weather->valid && is_recent
                          ? GetWeatherIcon(weather->condition, weather->IsNight(utc))
                          : nullptr;

    // Like the range, hidden by the side pane
    m_weather.SetHidden(side_pane_shown || !icon);
    if (icon)
    {
        lv_label_set_text_static(m_weather.description_label, icon);
        lv_label_set_text(m_weather.value_label, fmt::format("{}", weather->temperature).c_str());
    }
}

void
SpeedometerOnlyScreen::Layout(bool side_pane_shown, bool navigating)
{
    m_laid_out_for_side_pane = side_pane_shown;
    m_laid_out_for_navigation = navigating;

    // The navigation widget covers the bottom left part of the histogram
    lv_obj_set_hidden(m_histogram, side_pane_shown || navigating);
    m_range.SetHidden(side_pane_shown);
    m_consumption.SetHidden(side_pane_shown);

    // A single line above the navigation description box, with "Trip" above the time
    m_trip_time.Align(LV_ALIGN_BOTTOM_RIGHT,
                      navigating ? kTripTimeNavigationPosition : kTripTimePosition);
    lv_obj_set_hidden(m_trip_distance.description_label, navigating);
    lv_obj_set_hidden(m_trip_time.description_label, !navigating);
    if (navigating)
    {
        m_trip_distance.AlignTo(
            m_trip_time.container, LV_ALIGN_OUT_LEFT_BOTTOM, kTripDistanceNavigationOffset);
    }
    else
    {
        m_trip_distance.Align(LV_ALIGN_BOTTOM_RIGHT, kTripDistancePosition);
    }

    if (side_pane_shown)
    {
        lv_obj_align(m_speedometer_box, LV_ALIGN_CENTER, kSpeedometerBoxSidePaneXOffset, 0);
        m_battery.Align(LV_ALIGN_TOP_LEFT, kBatterySidePanePosition);
        m_power.AlignTo(m_speedometer_box, LV_ALIGN_OUT_BOTTOM_MID, {0, 8});
    }
    else
    {
        lv_obj_align(m_speedometer_box, LV_ALIGN_TOP_MID, 0, kSpeedometerBoxY);
        m_battery.Align(LV_ALIGN_TOP_LEFT, kBatteryPosition);
        m_power.Align(LV_ALIGN_TOP_MID, {kPowerX, PowerY()});
    }
}

void
SpeedometerOnlyScreen::DrawHistogramLines(lv_layer_t* layer)
{
    // Drawn via LVGL (not directly into the buffer), so that it's ordered after the screen
    // background fill, which might otherwise be done afterwards and cover the lines
    constexpr auto kWidth = kHistogramBarWidth * (TripComputer::kNumberOfRecentEntries + 1) + 8;

    auto draw_dashed_line = [layer](int32_t x_from, int32_t x_to, int32_t y, lv_color_t color) {
        lv_draw_line_dsc_t dsc;

        lv_draw_line_dsc_init(&dsc);
        dsc.color = color;
        dsc.width = 1;
        dsc.dash_width = 4;
        dsc.dash_gap = 4;
        dsc.p1 = {x_from, y};
        dsc.p2 = {x_to, y};

        lv_draw_line(layer, &dsc);
    };

    for (auto y : {hal::GetDisplayExtents().height - kMaxHistogramBarHeight,
                   hal::GetDisplayExtents().height - kMaxHistogramBarHeight / 2})
    {
        draw_dashed_line(64, kWidth - 16, y, lv_color_white());
        draw_dashed_line(kWidth - 16, kWidth, y, lv_color_make(128, 128, 128));
    }
}

void
SpeedometerOnlyScreen::HandleInput(const Input::Event& event)
{
    int dx = 0;
    auto map_screen = static_cast<MapScreen*>(m_parent.m_map_screen.get());

    switch (event.type)
    {
    case hal::IInput::EventType::kLeft:
        dx = -1;
        break;
    case hal::IInput::EventType::kRight:
        dx = 1;
        break;
    case hal::IInput::EventType::kButtonDown:
        if (m_parent.m_state.Get<AS::is_moving>() == false || m_parent.m_state.Get<AS::demo_mode>())
        {
            m_parent.ActivateScreen(*m_parent.m_settings_menu_screen);
        }
        return;
    default:
        break;
    }

    if (dx == -1)
    {
        map_screen->SetZoom(kDefaultZoom);
        m_parent.ActivateScreen(*m_parent.m_map_screen, UserInterface::Transition::kPrevious);
    }
    else if (dx == 1)
    {
        m_parent.ActivateScreen(*m_parent.m_trip_meter_screen, UserInterface::Transition::kNext);
    }
}

void
SpeedometerOnlyScreen::SetHelp(bool on)
{
    if (!on)
    {
        m_explanatory_bubbles.clear();
        return;
    }

    m_explanatory_bubbles.push_back(
        std::make_unique<SpeechBubble>(m_temperature.description_label,
                                       SpeechBubble::Direction::kLeft,
                                       "Temperatures of the\ncontroller etc,\nif available",
                                       Point {0, 20}));
    m_explanatory_bubbles.push_back(std::make_unique<SpeechBubble>(m_trip_time.value_label,
                                                                   SpeechBubble::Direction::kLeft,
                                                                   "Current trip time and distance",
                                                                   Point {0, 0}));
}
