#pragma once

#include "application_state.hh"
#include "base_thread.hh"
#include "digital_speedometer_widget.hh"
#include "double_tap_detector.hh"
#include "hal/i_blitter.hh"
#include "hal/i_display.hh"
#include "hal/i_gpio.hh"
#include "hal/i_input.hh"
#include "hal/i_pm.hh"
#include "i_display_properties.hh"
#include "image.hh"
#include "input.hh"
#include "menu_screen.hh"
#include "message_box.hh"
#include "messages.hh"
#include "ota_updater.hh"
#include "post_office.hh"
#include "screen_slide.hh"
#include "speech_bubble.hh"
#include "tile_cache.hh"
#include "trip_computer.hh"
#include "wgs84_to_osm_point.hh"

#include <array>
#include <etl/queue_spsc_atomic.h>
#include <lvgl.h>
#include <optional>
#include <span>

class MapScreen;
class TripMeterScreen;
class SettingsMenuScreen;
class OtaUpdateScreen;
class SpeedometerOnlyScreen;
class HomeIndicator;
class IncomingCallScreen;
class SidePane;
class NavigationWidget;
class ClockWidget;

constexpr auto kPowerBarWidth = 10;
// The x position of the indicator icons at the right
constexpr auto kIndicatorColumn = hal::GetDisplayExtents().width - kPowerBarWidth - 48;

class UserInterface : public os::BaseThread
{
public:
    friend class MapScreen;
    friend class TripMeterScreen;
    friend class SettingsMenuScreen;
    friend class OtaUpdateScreen;
    friend class SpeedometerOnlyScreen;
    friend class HomeIndicator;
    friend class WifiIndicator;
    friend class IncomingCallScreen;

    class ScreenBase
    {
    public:
        explicit ScreenBase(UserInterface& parent, lv_obj_t* screen)
            : m_parent(parent)
            , m_screen(screen)
        {
        }

        virtual ~ScreenBase() = default;
        virtual void Update() = 0;
        virtual void HandleInput(const Input::Event& event) = 0;

        // The navigation widget is shown (during navigation) on screens which want it
        virtual bool ShowsNavigation() const
        {
            return false;
        }

        virtual void OnActivation()
        {
        }

        virtual void OnDeactivation()
        {
            UpdateHelp();
        }

        void UpdateHelp()
        {
            for (auto& bubble : m_explanatory_bubbles)
            {
                bubble->Update();
            }
        }

        void Activate()
        {
            // Too slow for now
            //lv_screen_load_anim(m_screen, LV_SCREEN_LOAD_ANIM_FADE_OUT, 200, 0, false);
            lv_screen_load(m_screen);
        }

        lv_obj_t* GetLvglObj()
        {
            return m_screen;
        }

        virtual void SetHelp(bool on) = 0;

    protected:
        UserInterface& m_parent;

        lv_obj_t* m_screen {nullptr};
        std::vector<std::unique_ptr<SpeechBubble>> m_explanatory_bubbles;
    };

    class IndicatorBase
    {
    public:
        friend class UserInterface;

        // Warnings use the large font, and status icons (connected etc) the small one
        IndicatorBase(UserInterface& parent,
                      const Point& position,
                      const lv_font_t* font = nullptr);
        virtual ~IndicatorBase() = default;

        virtual void Update(ApplicationState& state) = 0;

        // Force showing, assuming it's on a compatible screen
        virtual void ForceShow()
        {
            lv_obj_set_hidden(m_indicator_label, false);
        }

    protected:
        UserInterface& m_parent;
        lv_obj_t* m_indicator_label {nullptr};
    };

    UserInterface(hal::IDisplay& display,
                  hal::IBlitter& blitter,
                  std::unique_ptr<hal::IPm::ILock> pm_lock,
                  hal::IInput& input,
                  OtaUpdater& ota_updater,
                  ApplicationState& state,
                  PostOffice<MSG::AllMessages>& post_office,
                  TileCache& tile_cache,
                  TripComputer& trip_computer);

    ~UserInterface() override;

    // The background of the (non-map) screens. Also used to fill the display at startup
    static lv_color_t GetBackgroundColor()
    {
        return lv_color_make(47, 47, 58);
    }

    bool OnMapScreen() const
    {
        return m_current_screen == m_map_screen.get();
    }

    bool OnTripMeterScreen() const
    {
        return m_current_screen == m_trip_meter_screen.get();
    }

    bool OnSpeedometerScreen() const
    {
        return m_current_screen == m_speedometer_only_screen.get();
    }

    bool OnCallScreen() const
    {
        return m_current_screen == m_incoming_call_screen.get();
    }

    bool OnMenuScreen() const
    {
        return m_current_screen == m_settings_menu_screen.get();
    }


    bool SidePaneShown() const;


    void ShowHelp()
    {
        SetHelp(true);
    }

    void HideHelp()
    {
        SetHelp(false);
    }

    bool ShowMessagesIcon() const;

    // Show a modal message box (replacing any open one). Input goes to it until it's closed.
    void ShowMessageBox(const std::string& title,
                        const std::string& text,
                        std::vector<MessageBox::Button> buttons);

private:
    // Running for this long means that an updated application works
    static constexpr auto kApplicationValidTime = 10s;

    void SetHelp(bool on);

    struct CurrentTrip
    {
        float start_wh_consumed {0};
        float start_wh_regenerated {0};
    };


    void OnStartup() final;
    std::optional<milliseconds> OnActivation() final;

    void ResetTrip();
    void DrawPowerBar(uint16_t* dst);

    // Version and map attribution
    void ShowAbout();

    void ShowIncomingCall(const MSG::incoming_call& call);
    // The call ended on the phone side (hung up, missed, ...)
    void HideIncomingCall();

    void DismissMessage(const MSG::dismiss_message& msg);
    void ShowMessage(const MSG::message& msg);

    // Hide the pane during calls
    void UpdateSidePane();
    // The status icons are at the bottom of the screen on the map, otherwise below the warnings
    void PlaceStatusIndicators();

    // LVGL short click on the touch device. Detects double taps
    void OnTouchShortClick();

    // Return to the screen which was active before the call
    void EndIncomingCall();

    enum class Transition : uint8_t
    {
        kNone,
        // Slide the next screen up, or the current down. Only on rotated displays
        kNext,
        kPrevious,
    };

    // LVGL has rendered a full frame
    void OnFrameRendered(uint16_t* frame);
    // Fill the back buffer of the display and flip it
    void Present(std::span<const hal::BlitOperation> blits);

    // Slide from the last rendered frame to the next one. Can also be used within a screen
    void PrepareSlide(Transition transition);
    // Show the next frame of the ongoing slide. Returns the time to the one after that
    milliseconds StepSlide();

    // Force activates even during the startup indicator display
    void ActivateScreen(ScreenBase& screen,
                        Transition transition = Transition::kNone,
                        bool force = false)
    {
        if (!force && m_show_all_indicators_timer && !m_show_all_indicators_timer->IsExpired())
        {
            // Don't allow switching until indicators have shown
            return;
        }

        PrepareSlide(transition);
        screen.OnActivation();
        screen.Activate();
        if (m_current_screen)
        {
            m_current_screen->OnDeactivation();
        }
        m_current_screen = &screen;
    }

    hal::IDisplay& m_display;
    hal::IBlitter& m_blitter;

    std::unique_ptr<hal::IPm::ILock> m_pm_lock;
    hal::IInput& m_input;
    OtaUpdater& m_ota_updater;

    ApplicationState& m_state;
    PostOffice<MSG::AllMessages>& m_post_office;

    TileCache& m_tile_cache;
    TripComputer& m_trip_computer;

    ApplicationState::PartialReadOnlyCache<AS::pixel_position> m_state_cache;
    uint32_t m_distance_home_meters {0};

    CurrentTrip m_current_trip_start;

    lv_display_t* m_lvgl_display {nullptr};
    // The default font of the theme, see OnStartup()
    lv_font_t m_theme_font {};
    uint32_t m_next_redraw_time {0};

    // With rotation, LVGL renders to the first of these. They are swapped before a slide, so that
    // the second then has the old screen
    std::array<uint16_t*, 2> m_render_buffers {};
    std::unique_ptr<SingleColorImage> m_extra_render_buffer;
    // Started when the new screen has been rendered
    std::optional<ScreenSlide::Direction> m_pending_slide;
    std::optional<ScreenSlide> m_slide;

    etl::queue_spsc_atomic<Input::Event, 8> m_input_queue;
    int16_t m_enc_diff {0};
    lv_indev_state_t m_button_state {LV_INDEV_STATE_RELEASED};
    lv_indev_state_t m_touch_state {LV_INDEV_STATE_RELEASED};
    lv_point_t m_touch_point {0, 0};

    // Corner zones about the size of the speedometer box
    DoubleTapDetector m_double_tap_detector {hal::GetDisplayExtents().width,
                                             hal::GetDisplayExtents().height,
                                             DigitalSpeedometerWidget::kBoxWidth,
                                             DigitalSpeedometerWidget::kBoxDimensions};
    std::optional<hal::IInput::EventType> m_double_tap_event;

    ListenerCookie m_state_listener;
    ListenerCookie m_input_listener;
    std::unique_ptr<Mailbox<MSG::AllMessages>> m_mailbox;

    os::TimerHandle m_trip_start_initial_timer;
    os::TimerHandle m_menu_destructor;
    os::TimerHandle m_show_all_indicators_timer;
    os::TimerHandle m_show_help_timer;
    os::TimerHandle m_application_valid_timer;

    lv_indev_t* m_lvgl_input_dev {nullptr};
    lv_indev_t* m_lvgl_touch_input_dev {nullptr};

    std::unique_ptr<ScreenBase> m_map_screen;
    std::unique_ptr<ScreenBase> m_trip_meter_screen;
    std::unique_ptr<ScreenBase> m_speedometer_only_screen;
    std::unique_ptr<ScreenBase> m_settings_menu_screen;
    std::unique_ptr<ScreenBase> m_ota_update_screen;
    // Not part of m_screens, since it's only shown on calls
    std::unique_ptr<ScreenBase> m_incoming_call_screen;
    ScreenBase* m_screen_before_call {nullptr};

    etl::vector<ScreenBase*, 5> m_screens;
    ScreenBase* m_current_screen {nullptr};

    std::unique_ptr<DigitalSpeedometerWidget> m_digital_speedometer;
    std::unique_ptr<NavigationWidget> m_navigation;
    std::unique_ptr<ClockWidget> m_clock;
    std::vector<std::unique_ptr<IndicatorBase>> m_indicators;
    std::vector<std::unique_ptr<SpeechBubble>> m_explanatory_bubbles;

    std::unique_ptr<MessageBox> m_message_box;

    std::unique_ptr<SidePane> m_side_pane;

    bool m_help_enabled {false};
};
