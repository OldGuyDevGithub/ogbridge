# Copyright (c) 2026 OldGuyDevelopment

idf_component_register(
    SRCS
        "main.c"
        "wifi.c"
        "wifi_setup.c"
        "webserver.c"
        "udp_comm.c"
        "button.c"
        "zigbee_driver.c"
        "zb_vlink.c"
        "radio_diag.c"
        "radio_board.c"
        "radio_line.c"
        "crash_note.c"
        "ota.c"
        "bridge_status.c"
        "rcp_src_match.c"
        "rcp_rx_channel.c"
        "led_status.c"
        "log_sink.c"
    INCLUDE_DIRS
        "."
        "../include"
    REQUIRES
        nvs_flash
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        app_update
        esp_app_format
        bootloader_support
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

# Radio diagnostics (radio_diag.c): see every frame that enters or leaves the stack
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=ezb_plat_radio_receive_done"
    "-Wl,--wrap=ezb_plat_radio_transmit_started"
    "-Wl,--wrap=ezb_plat_radio_transmit_done")

# Keep the reason of a crash across the restart (crash_note.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")

# External radio: working removal from its waiting-data table (rcp_src_match.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-u __wrap_ezb_plat_radio_add_src_match_entry"   # nothing else pulls the file in
    "-Wl,--wrap=ezb_plat_radio_add_src_match_entry"
    "-Wl,--wrap=ezb_plat_radio_clear_src_match_entry"
    "-Wl,--wrap=ezb_plat_radio_clear_src_match_entries")

# External radio: the channel of received frames, needed to join (rcp_rx_channel.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ezb_plat_radio_receive")

# The firmware of the radio board is part of this one, for both kinds of board (radio_board.c).
# Build it first, see "Build and flash" in radio/README.md.
idf_build_get_property(project_dir PROJECT_DIR)
foreach(chip esp32h2 esp32c6)
    set(image "${project_dir}/radio/build/${chip}/ogbridge_radio.bin")
    if(EXISTS "${image}")
        configure_file("${image}" "${CMAKE_CURRENT_BINARY_DIR}/radio_${chip}.bin" COPYONLY)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/radio_${chip}.bin" BINARY)
        string(TOUPPER ${chip} name)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE RADIO_IMAGE_${name}=1)
    else()
        message(WARNING "No firmware for a radio board with ${chip}: it will not be updated over WiFi")
    endif()
endforeach()
