# Copyright (c) 2026 OldGuyDevelopment
#
# Zigbee radio firmware for the second chip (ESP32-H2 or ESP32-C6): the ESP-IDF
# example ot_rcp, unchanged, with the settings in sdkconfig.defaults and what
# components/bridge_radio hooks in.  See README.md.
cmake_minimum_required(VERSION 3.16)

set(OT_RCP "$ENV{IDF_PATH}/examples/openthread/ot_rcp")
set(EXTRA_COMPONENT_DIRS "${OT_RCP}/main")
set(SDKCONFIG_DEFAULTS "${OT_RCP}/sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../version.txt" PROJECT_VER)   # one version for all chips
project(ogbridge_radio)
