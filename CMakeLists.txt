# rm08head: the RM-08 remote control head (Guition 7" ESP32-P4 panel).
cmake_minimum_required(VERSION 3.16)

# Wi-Fi credentials and the OTA token stay out of git: secrets/sdkconfig.secrets (see README). A release build
# (./head release VERSION) never reads them.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/secrets/sdkconfig.secrets" AND NOT DEFINED RELEASE_VERSION)
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;secrets/sdkconfig.secrets")
else()
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
endif()
# Another board: -D BOARD=headless adds boards/headless.defaults (./head build headless)
if(DEFINED BOARD)
    list(APPEND SDKCONFIG_DEFAULTS "boards/${BOARD}.defaults")
endif()

# Each build gets its own version, so an OTA visibly changes it; a release, its number.
if(DEFINED RELEASE_VERSION)
    set(PROJECT_VER "${RELEASE_VERSION}")
else()
    string(TIMESTAMP PROJECT_VER "%Y%m%d.%H%M%S" UTC)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rm08head)
