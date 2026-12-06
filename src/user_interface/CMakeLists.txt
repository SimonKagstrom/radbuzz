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

convert_font(radbuzz_turn_symbols_60
    ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/MaterialSymbolsOutlined_FILL_GRAD_opsz_wght.ttf
    60
    # kDestination kStraight kTurnRight kTurnLeft kTurnSharpRight kTurnSharpLeft kTurnSlightRight kTurnSlightLeft kUturnRight kUturnLeft kRampRight kRampLeft kForkRight kForkLeft kRoundaboutRight kRoundaboutLeft kMerge (phone)
    0xe0c8,0xeb95,0xebab,0xeba6,0xebaa,0xeba7,0xeb9a,0xeba4,0xeba2,0xeba1,0xeb96,0xeb9c,0xebac,0xeba0,0xeba3,0xeb99,0xeb98,0xe0b0
    ""
)

convert_symbols(radbuzz_symbols_40
    40
    # Battery, GPS, WiFi, BLE, home, pause, warning, call, drive ("email") (see lv_symbol_def.h), " "
    0xf240-0xf244,0xf124,0xf1eb,0xf293,0xf015,0xf04C,0xf071,0xf095,0xf01C,0x50,0x20
)

convert_symbols(radbuzz_symbols_22
    22
    # Home, pause, WiFi, BLE (the small status indicators). Via the fallback of the theme font:
    # left/right (the menu), ok, close, keyboard, backspace, new line (the keyboard), eye open/close
    # (show the password)
    0xf015,0xf04C,0xf1eb,0xf293,0xf053,0xf054,0xf00c,0xf00d,0xf11c,0xf55a,0xf8a2,0xf06e,0xf070
)

# The wifi networks list, from Material Symbols:
# check lock signal_wifi_0_bar network_wifi_1_bar network_wifi_2_bar network_wifi_3_bar signal_wifi_4_bar
convert_font(radbuzz_wifi_symbols_22
    ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/MaterialSymbolsOutlined_FILL_GRAD_opsz_wght.ttf
    22
    0xe5ca,0xe897,0xf0b0,0xebe4,0xebd6,0xebe1,0xe1d8
    ""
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
    image_cache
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
    radbuzz_symbols_40_library
    radbuzz_font_40_library
    radbuzz_font_60_library
    radbuzz_font_120_library
    radbuzz_symbols_22_library
    radbuzz_turn_symbols_60_library
    radbuzz_wifi_symbols_22_library
)
