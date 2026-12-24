#pragma once

#include "radbuzz_symbols_22.h"
#include "user_interface.hh"

#include <fmt/format.h>

class BatteryIndicator final : public UserInterface::IndicatorBase
{
public:
    BatteryIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position)
        , m_bms_label(lv_label_create(lv_layer_top()))
    {
        lv_label_set_recolor(m_bms_label, true);
        lv_label_set_text(m_bms_label, "•");

        lv_obj_align_to(m_bms_label, m_indicator_label, LV_ALIGN_OUT_LEFT_MID, -4, -4);
    }

    void Update(ApplicationState& state) final
    {
        const uint8_t battery_soc = state.Get<AS::battery::soc>();
        const char* bms_text = "#4CAF50 •#";

        if (battery_soc > 90)
        {
            m_text = fmt::format("#4CAF50 {}#", LV_SYMBOL_BATTERY_FULL);
        }
        else if (battery_soc > 75)
        {
            m_text = fmt::format("#4CAF50 {}#", LV_SYMBOL_BATTERY_3);
        }
        else if (battery_soc >= 40)
        {
            m_text = fmt::format("#4CAF50 {}#", LV_SYMBOL_BATTERY_2);
        }
        else if (battery_soc > 20)
        {
            m_text = fmt::format("#ffa500 {}#", LV_SYMBOL_BATTERY_1);
            bms_text = "#ffa500 •#";
        }
        else
        {
            m_text = fmt::format("#F44336 {}#", LV_SYMBOL_BATTERY_EMPTY);
            bms_text = "#F44336 •#";
        }
        lv_label_set_text(m_indicator_label, m_text.c_str());
        lv_label_set_text(m_bms_label, bms_text);

        lv_obj_set_hidden(m_indicator_label,
                          m_parent.OnTripMeterScreen() || m_parent.OnSpeedometerScreen());
        lv_obj_set_hidden(m_bms_label,
                          m_parent.OnTripMeterScreen() || m_parent.OnSpeedometerScreen() ||
                              !state.Get<AS::bms_data>()->valid);
    }

    void ForceShow() final
    {
        if (m_parent.OnMapScreen())
        {
            IndicatorBase::ForceShow();
        }
    }

private:
    std::string m_text;
    lv_obj_t* m_bms_label {nullptr};
};

class WifiIndicator final : public UserInterface::IndicatorBase
{
public:
    WifiIndicator(UserInterface& parent, ApplicationState& state, const Point& position)
        : UserInterface::IndicatorBase(parent, position, &radbuzz_symbols_22)
        , m_state_cache(state)
    {
        SetBright(false);
    }

    void Update(ApplicationState&) final
    {
        auto& co = m_state_cache.Pull().OnNewValue<AS::traccar::upload_active>([this](auto active) {
            SetBright(active);
            if (active)
            {
                m_blink_timer = m_parent.StartTimer(kBlinkTime, [this]() {
                    SetBright(!m_bright);
                    // Timers expire after the display has been updated
                    m_parent.Awake();

                    return kBlinkTime;
                });
            }
            else
            {
                m_blink_timer = nullptr;
            }
        });

        lv_obj_set_hidden(m_indicator_label, !co.Get<AS::wifi::connected>());
    }

private:
    static constexpr auto kBlinkTime = milliseconds(500);

    void SetBright(bool bright)
    {
        m_bright = bright;
        lv_label_set_text(
            m_indicator_label,
            fmt::format("#{} {}#", bright ? "00E676" : "4CAF50", LV_SYMBOL_WIFI).c_str());
    }

    ApplicationState::PartialReadOnlyCache<AS::wifi::connected, AS::traccar::upload_active>
        m_state_cache;
    bool m_bright {false};
    os::TimerHandle m_blink_timer;
};


class BluetoothIndicator final : public UserInterface::IndicatorBase
{
public:
    BluetoothIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position, &radbuzz_symbols_22)
    {
        lv_label_set_text(m_indicator_label,
                          fmt::format("#4CAF50 {}#", LV_SYMBOL_BLUETOOTH).c_str());
    }

    void Update(ApplicationState& state) final
    {
        lv_obj_set_hidden(m_indicator_label, !state.Get<AS::bluetooth::connected>());
    }
};


class PausedIndicator final : public UserInterface::IndicatorBase
{
public:
    PausedIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position, &radbuzz_symbols_22)
    {
        lv_label_set_text(m_indicator_label, fmt::format("#4CAF50 {}#", LV_SYMBOL_PAUSE).c_str());
    }

    void Update(ApplicationState& state) final
    {
        lv_obj_set_hidden(m_indicator_label, state.Get<AS::is_moving>());
    }
};


class GpsLostIndicator final : public UserInterface::IndicatorBase
{
public:
    GpsLostIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position)
    {
        lv_label_set_text(m_indicator_label, fmt::format("#ffa500 {}# ", LV_SYMBOL_GPS).c_str());
    }

    void Update(ApplicationState& state) final
    {
        if (state.Get<AS::gps::status>() == GpsStatus::kPositionValid)
        {
            lv_obj_set_hidden(m_indicator_label, true);
            return;
        }

        // Show
        lv_obj_set_hidden(m_indicator_label, false);
        if (state.Get<AS::gps::status>() == GpsStatus::kNoFix)
        {
            lv_label_set_text(m_indicator_label,
                              fmt::format("#ffa500 {}# ", LV_SYMBOL_GPS).c_str());
        }
        else
        {
            // Silent, i.e., no incoming data from the GPS - mark red for debugging
            lv_label_set_text(m_indicator_label,
                              fmt::format("#F44336 {}# ", LV_SYMBOL_GPS).c_str());
        }
    }
};


class OverheatedIndicator final : public UserInterface::IndicatorBase
{
public:
    OverheatedIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position)
    {
        lv_label_set_text(m_indicator_label,
                          fmt::format("#F44336 {}# ", LV_SYMBOL_WARNING).c_str());
    }

    void Update(ApplicationState& state) final
    {
        lv_obj_set_hidden(m_indicator_label, !state.Get<AS::overheated>());
    }
};

class HomeIndicator final : public UserInterface::IndicatorBase
{
public:
    using UserInterface::IndicatorBase::IndicatorBase;

    void Update(ApplicationState& state) final
    {
        auto range = state.Get<AS::estimated_range_km>() * 1000.0f;
        bool hide = false;

        if (m_parent.m_distance_home_meters / range > 1.0f)
        {
            m_text = fmt::format("#F44336 {}# ", LV_SYMBOL_HOME);
        }
        else if (m_parent.m_distance_home_meters / range > 0.75f)
        {
            m_text = fmt::format("#ffa500 {}# ", LV_SYMBOL_HOME);
        }
        else
        {
            hide = true;
        }

        lv_obj_set_hidden(m_indicator_label, hide);
        lv_label_set_text(m_indicator_label, m_text.c_str());
    }

private:
    std::string m_text;
};


class CallIndicator final : public UserInterface::IndicatorBase
{
public:
    using UserInterface::IndicatorBase::IndicatorBase;

    CallIndicator(UserInterface& parent, const Point& position)
        : UserInterface::IndicatorBase(parent, position)
    {
    }

    void Update(ApplicationState& state) final
    {
        // The same place for both. During a call, the messages can wait
        if (state.Get<AS::call_ongoing>())
        {
            lv_label_set_text(m_indicator_label,
                              fmt::format("#4CAF50 {}# ", LV_SYMBOL_CALL).c_str());
            // Drawn on top of the side pane, so hidden when it's shown
            lv_obj_set_hidden(m_indicator_label,
                              m_parent.OnCallScreen() || m_parent.SidePaneShown());
        }
        else
        {
            lv_label_set_text(m_indicator_label,
                              fmt::format("#4CAF50 {}# ", LV_SYMBOL_DRIVE).c_str());
            // Not shown when the side pane is
            lv_obj_set_hidden(m_indicator_label, !m_parent.ShowMessagesIcon());
        }
    }

private:
    std::string m_text;
};
