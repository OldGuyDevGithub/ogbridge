# Copyright (c) 2026 OldGuyDevelopment

# radio_line.c is shared with the main firmware
idf_component_register(SRCS "bridge_radio.c" "../../../main/radio_line.c"
                       PRIV_INCLUDE_DIRS "../../../include"
                       REQUIRES esp_app_format esp_timer openthread
                       PRIV_REQUIRES app_update driver esp_system riscv)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-u __wrap_otGetVersionString"      # nothing else pulls the file in
    "-Wl,--wrap=otGetVersionString"
    "-Wl,--wrap=otAppNcpInit"
    "-Wl,--wrap=otNcpHdlcReceive"
    "-Wl,--wrap=otPlatUartSend"
    "-Wl,--wrap=otPlatRadioSetPanId"
    "-Wl,--wrap=esp_panic_handler")
