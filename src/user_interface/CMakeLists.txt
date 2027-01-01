include(FetchContent)

FetchContent_Declare(
  chivo_fonts
  GIT_REPOSITORY https://github.com/Omnibus-Type/Chivo.git
  GIT_TAG        384c6d3ad00f76be6f76f998a310335e3eb460a2
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(chivo_fonts)

set(GENERAL_FONT "${chivo_fonts_SOURCE_DIR}/fonts/Chivo/ttf/Chivo-Medium.ttf")
set(NUMBERS_FONT "${chivo_fonts_SOURCE_DIR}/fonts/Chivo Mono/ttf/ChivoMono-Medium.ttf")

# Font with size 22, containing all ASCII characters (0x20...0x7F) and some extra symbols.
convert_font(radbuzz_font_22
    ${GENERAL_FONT}
    22
    # ASCII, Latin-1 (Western European) and Latin Extended-A (Central European, Baltic,
    # Turkish), plus Romanian ȘșȚț. Chivo lacks the dot operator ⋅ (U+22C5, used by e.g.
    # Google Calendar), so render it with the middle dot · (U+B7) glyph
    0x20-0x7F,0xA0-0x17F,0x218-0x21B,0xB7=>0x22C5
    # Typographic quotes/dashes, bullet, ellipsis, euro
    "–—‘’‚“”„•…€"
)

# Big font with numbers plus a few extras
convert_font(radbuzz_font_60
    ${GENERAL_FONT}
    60
    0x20,0x30-0x39
    "%:./-"
)

# Big font for only numbers
convert_font(radbuzz_font_40
    ${NUMBERS_FONT}
    40
    0x30-0x39
    "%:./-"
)

# Huge font for only numbers
convert_font(radbuzz_font_120
    ${NUMBERS_FONT}
    120
    0x30-0x39
    ""
)

# The turn symbols (TurnSymbol), plus the phone for incoming calls
convert_material_symbols(radbuzz_turn_symbols_60 60 4
    ICONS
        location_on straight turn_right turn_left turn_sharp_right turn_sharp_left
        turn_slight_right turn_slight_left u_turn_right u_turn_left ramp_right ramp_left
        fork_right fork_left roundabout_right roundabout_left merge call
)

# The large indicators. battery_low is about 25%
convert_material_symbols(radbuzz_indicators_48 48 4
    ICONS
        battery_full_alt battery_horiz_075 battery_horiz_050 battery_low battery_horiz_000
        call home location_searching mail warning
)

# The weather conditions (WeatherCondition), with night variants
convert_material_symbols(radbuzz_weather_48 48 4
    ICONS
        sunny clear_night partly_cloudy_day partly_cloudy_night cloud cloudy_filled foggy air
        rainy_light rainy rainy_heavy rainy_snow weather_snowy thunderstorm
)

# The small status indicators, and home on the map
convert_material_symbols(radbuzz_indicators_28 28 4
    ICONS
        bluetooth home pause wifi
)

convert_symbols(radbuzz_symbols_22
    22
    # Via the fallback of the theme font: left/right (the menu), ok, close, keyboard, backspace,
    # new line (the keyboard), eye open/close (show the password). See lv_symbol_def.h
    0xf053,0xf054,0xf00c,0xf00d,0xf11c,0xf55a,0xf8a2,0xf06e,0xf070
)

# The wifi networks list
convert_material_symbols(radbuzz_wifi_symbols_22 22 4
    ICONS
        check lock signal_wifi_0_bar network_wifi_1_bar network_wifi_2_bar network_wifi_3_bar
        signal_wifi_4_bar
)

# Small font
convert_font(radbuzz_font_16
    ${GENERAL_FONT}
    16
    0x20-0x7F
    "W+-%"
)

# Small font, only numbers
convert_font(radbuzz_numbers_font_16
    ${NUMBERS_FONT}
    16
    0x30-0x39
    "Wmih+-% "
)

add_library(user_interface EXCLUDE_FROM_ALL
    clock_widget.cc
    digital_speedometer_widget.cc
    incoming_call_screen.cc
    map_screen.cc
    message_box.cc
    navigation_widget.cc
    ota_update_screen.cc
    screen_slide.cc
    settings/password_entry.cc
    settings/settings_menu_screen.cc
    settings/wifi_network_list.cc
    settings/wifi_page.cc
    side_pane.cc
    speech_bubble.cc
    speedometer_only_screen.cc
    trip_meter_screen.cc
    ui_style.cc
    user_interface.cc
)

target_include_directories(user_interface
PUBLIC
    include
)

target_link_libraries(user_interface
PUBLIC
    application_state
    base_thread
    display_properties
    lvgl
    input
    tile_cache
    trip_computer
    ota_updater
    radbuzz_font_16_library
    ui_menu
    radbuzz_messages
PRIVATE
    bresenham
    cohen_sutherland
    git_version_header
    radbuzz_numbers_font_16_library
    radbuzz_font_22_library
    radbuzz_indicators_28_library
    radbuzz_indicators_48_library
    radbuzz_font_40_library
    radbuzz_font_60_library
    radbuzz_font_120_library
    radbuzz_symbols_22_library
    radbuzz_turn_symbols_60_library
    radbuzz_weather_48_library
    radbuzz_wifi_symbols_22_library
)
