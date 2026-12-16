# The panel's own display code and fonts, from the main firmware (../../main), and the C6 image to install.
set(M ${CMAKE_CURRENT_SOURCE_DIR}/../../main)
idf_component_register(
    SRCS "setup.c" "${M}/display.c" "${M}/draw.c"
    INCLUDE_DIRS "." "${M}"
    EMBED_FILES "${M}/splash.rle" "${M}/layout.rle" "${M}/layout_down.rle" "${M}/layout_mic.rle"
                "${M}/layout_mic_down.rle" "${M}/logo_anim.bin" "${M}/icons.bin" "${M}/font.bin" "${M}/font_mid.bin"
                "${M}/font_big.bin" "${M}/font_t.bin" "${M}/font_tb.bin" "${M}/font_n.bin" "${M}/font_dm.bin"
                "${M}/font_dl.bin" "${CMAKE_CURRENT_SOURCE_DIR}/../../firmware/c6/network_adapter_esp32c6_3.1.0.bin"
    # no REQUIRES: as the main component, it gets every component in the build
)
