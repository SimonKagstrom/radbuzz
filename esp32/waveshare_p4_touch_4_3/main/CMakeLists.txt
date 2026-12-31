# Register the component
idf_component_register(SRCS "main.cc" INCLUDE_DIRS ""
    # The IDF components used by the regular CMake libraries. With MINIMAL_BUILD,
    # only these (and their dependencies) are processed and built
    PRIV_REQUIRES
        app_update
        bt
        driver
        esp-tls
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_ledc
        esp_driver_ppa
        esp_driver_rmt
        esp_driver_twai
        esp_driver_uart
        esp_eth
        esp_http_client
        esp_http_server
        esp_lcd
        esp_mm
        esp_netif
        esp_partition
        esp_pm
        esp_timer
        esp_wifi
        fatfs
        freertos
        mbedtls
        nvs_flash
        sdmmc
        spi_flash
        vfs
)

# Defer esp_hosted init from its constructor to app_main (see __wrap_esp_hosted_init)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_hosted_init")

# ... but use regular CMake for the rest
target_link_libraries(${COMPONENT_TARGET}
    idf::freertos
    idf::spi_flash
    idf::esp_partition
    idf::vfs
    idf::fatfs
    idf::sdmmc
    idf::espressif__esp_hosted
    wifi_client_esp32
    httpd_ota_updater_esp32
    backlight_ledc_esp32
    blitter_esp32
    ble_connection
    ble_server_esp32
    button_debouncer
    can_esp32
    clock_handler
    disk_volume_handler
    gadget_bridge
    geographic_brightness_controller
    git_version_header
    king_shark_bms
    vesc_can_bus_handler
    rotary_encoder
    sdcard_esp32
    gpio_esp32
    app_simulator
    uart_gps_esp32
    stepper_motor_esp32
    nvm_esp32
    os_implementation
    pm_esp32
    touch_esp32
    input
    uart_esp32
    st7701_display_esp32
    st7701_panel_waveshare_4_3
    buzz_handler
    tile_cache
    storage
    user_interface
    temperature_monitor
    speedometer_handler
    traccar_uploader
    trip_compactor
    trip_computer
    trip_recorder
    wifi_handler
    gps_reader
)
