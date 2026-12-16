# The web loader's setup image (rm08head-setup): installed in ota_0 beside Ferrite Touch in ota_1. It brings the
# ESP32-C6 to esp_hosted 3.1.0 from a copy it carries (the main firmware's esp_hosted 3.x can't use an older C6), using
# the esp_hosted 2.x host that talks to the C6 firmware these boards ship with, then starts Ferrite Touch.
cmake_minimum_required(VERSION 3.16)
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
# Another board: -D BOARD=waveshare-7b adds ../boards/waveshare-7b.defaults, as the main image does
if(DEFINED BOARD)
    list(APPEND SDKCONFIG_DEFAULTS "../boards/${BOARD}.defaults")
endif()
if(DEFINED RELEASE_VERSION)
    set(PROJECT_VER "${RELEASE_VERSION}")
else()
    string(TIMESTAMP PROJECT_VER "%Y%m%d.%H%M%S" UTC)
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rm08head-setup)
