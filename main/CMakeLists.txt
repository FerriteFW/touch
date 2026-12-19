idf_component_register(
    SRCS "main.c" "netlog.c" "wifi.c" "web.c" "console.c" "display.c" "draw.c" "radio.c" "touch.c" "ui.c" "audio.c" "net.c" "settings.c" "live.c" "health.c" "cat.c" "mcp.c" "tls.c" "drive.c" "touchview.c" "access.c" "ble.c" "fwcheck.c"
    INCLUDE_DIRS "."
    EMBED_FILES "splash.rle" "layout.rle" "layout_down.rle" "layout_mic.rle" "layout_mic_down.rle" "logo_anim.bin" "icons.bin" "font.bin" "font_mid.bin" "font_big.bin" "font_t.bin" "font_tb.bin" "font_n.bin" "font_dm.bin" "font_dl.bin"
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update
             esp_partition espcoredump esp_driver_usb_serial_jtag esp_timer esp_app_format
             esp_lcd esp_driver_ledc esp_driver_gpio esp_mm esp_hw_support usb esp_driver_i2c esp_driver_i2s esp_eth json esp_https_server esp_http_client mbedtls bt
)

# the web page, gzipped at build time and served as it is (web.c h_root)
set(PAGE_GZ ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz)
add_custom_command(OUTPUT ${PAGE_GZ}
    COMMAND gzip -9 -n -c ${CMAKE_CURRENT_SOURCE_DIR}/www/index.html > ${PAGE_GZ}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/www/index.html VERBATIM)
add_custom_target(web_page DEPENDS ${PAGE_GZ})
target_add_binary_data(${COMPONENT_LIB} ${PAGE_GZ} BINARY DEPENDS web_page)

# rust/head-core (Ferrite's Live View and state record decoding), built by ./head build before this
set(HEAD_CORE_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../rust/head-core/target/riscv32imafc-unknown-none-elf/release/libhead_core.a)
add_prebuilt_library(head_core ${HEAD_CORE_LIB})
target_link_libraries(${COMPONENT_LIB} PRIVATE head_core)
