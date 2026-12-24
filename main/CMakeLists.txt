idf_component_register(
    SRCS
        "main.c"
        "wifi.c"
        "webserver.c"
        "udp_comm.c"
        "button.c"
        "zigbee_driver.c"
        "zb_vlink.c"
        "radio_diag.c"
        "crash_note.c"
        "rcp_src_match.c"
        "led_status.c"
        "log_sink.c"
    INCLUDE_DIRS
        "."
        "../include"
    REQUIRES
        nvs_flash
        esp_coex
        esp_wifi
        ieee802154
        esp_netif
        esp_event
        esp_http_server
        lwip
        driver
        esp_timer
        freertos
        esp_hw_support
        spi_flash
        espressif__esp-zigbee-lib
        espressif__led_strip
)

# Virtual link: route the Zigbee core's radio transmit calls through
# __wrap_ezb_plat_radio_transmit() in zb_vlink.c.  The core library calls this
# platform function as an undefined symbol and libesp-zigbee-idf.native
# implements it, so --wrap intercepts exactly the stack → radio boundary.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ezb_plat_radio_transmit")

# Radio diagnostics (radio_diag.c): see every frame that enters or leaves the
# stack, and choose the 802.15.4 priority against WiFi at runtime.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=ezb_plat_radio_receive_done"
    "-Wl,--wrap=ezb_plat_radio_transmit_started"
    "-Wl,--wrap=ezb_plat_radio_transmit_done"
    "-Wl,--wrap=ieee802154_set_txrx_pti")

# Keep the reason of a crash across the restart (crash_note.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")

# External H2 radio: working removal from its waiting-data table (rcp_src_match.c)
if(CONFIG_ZB_RADIO_SPINEL_UART)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-u __wrap_ezb_plat_radio_add_src_match_entry"   # nothing else pulls the file in
        "-Wl,--wrap=ezb_plat_radio_add_src_match_entry"
        "-Wl,--wrap=ezb_plat_radio_clear_src_match_entry"
        "-Wl,--wrap=ezb_plat_radio_clear_src_match_entries")
endif()
