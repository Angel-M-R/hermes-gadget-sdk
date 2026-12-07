if(NOT CMAKE_SCRIPT_MODE_FILE)
    file(READ "${CMAKE_CURRENT_LIST_DIR}/wifi_setup.html" HG_WIFI_SETUP_HTML)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/wifi_setup.html")
    configure_file(wifi_setup_page.hpp.in wifi_setup_page.hpp @ONLY)
endif()

# RGB panels need the ESP32-S3's RGB LCD peripheral and its ST7701 component;
# other chips build a stand-in that reports no such display.
if(IDF_TARGET STREQUAL "esp32s3")
    set(HG_RGB_SRCS "port_rgb.cpp")
    set(HG_RGB_REQUIRES esp_lcd_st7701 esp_lcd_panel_io_additions)
else()
    set(HG_RGB_SRCS "port_rgb_none.cpp")
    set(HG_RGB_REQUIRES "")
endif()

idf_component_register(
    SRCS
        ${HG_RGB_SRCS}
        "main.cpp"
        "board.cpp"
        "port_amoled.cpp"
        "port_audio.cpp"
        "port_buttons.cpp"
        "port_codec.cpp"
        "port_cores3.cpp"
        "port_tca9554.cpp"
        "port_console.cpp"
        "port_diag.cpp"
        "port_display.cpp"
        "port_events.cpp"
        "port_ota.cpp"
        "port_parallel.cpp"
        "port_power.cpp"
        "port_latch_power.cpp"
        "../../drivers/axp2101.cpp"
        "../../drivers/cores3.cpp"
        "../../drivers/cw2017.cpp"
        "port_storage.cpp"
        "port_system.cpp"
        "port_touch.cpp"
        "port_wifi.cpp"
        "port_wifi_setup.cpp"
        "port_ws.cpp"
    INCLUDE_DIRS "." "../../drivers" "${CMAKE_CURRENT_BINARY_DIR}"
    REQUIRES core
    # "driver" pulls in GPIO, I2S, LEDC and SPI on every ESP-IDF 5.x release.
    # ESP-IDF 6.x dropped I2S and LEDC from that catch-all, so name them too;
    # both components exist in 5.x as well, where this is a no-op.
    PRIV_REQUIRES
        app_update
        driver
        esp_driver_i2s
        esp_driver_ledc
        esp_app_format
        esp_adc
        esp_event
        esp_lcd
        ${HG_RGB_REQUIRES}
        esp_netif
        esp_http_server
        esp_pm
        esp_psram
        esp_timer
        esp_wifi
        console
        nvs_flash
        mbedtls
        esp_websocket_client
)

# port_diag.cpp records a crash in RTC memory before the panic handler restarts
# the chip, so the next boot can report it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
