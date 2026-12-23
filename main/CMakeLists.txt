idf_component_register(
    SRCS
        "main.c"
        "wifi.c"
        "webserver.c"
        "udp_comm.c"
        "button.c"
        "zigbee_driver.c"
        "zb_vlink.c"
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
