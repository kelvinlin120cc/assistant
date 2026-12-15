# app_status_ui owns and packs the single ui_apps bundle: that partition holds
# exactly one GSPB, so every screen in the application contributes its scene here
# instead of packing a second bundle.
#
# Scene IDs follow the order of this list -- explicit input order, not CMake
# discovery -- and main.c's scene routing depends on it:
#   0 = assistant_status   (ui/main.json)
#   1 = wifi_select        (app_wifi_ui/ui/wifi_select.json)
set(mosaico_ui_bundle_scenes "ui/main.json")
list(APPEND mosaico_ui_bundle_scenes
    "${CMAKE_CURRENT_SOURCE_DIR}/../app_wifi_ui/ui/wifi_select.json")

idf_component_register(SRCS "app_status_ui.c"
    INCLUDE_DIRS "include"
    REQUIRES app_chat_log esp-gsp esp_mosaico_gsp_bundle log)

# Chat text comes from the network, so its glyph set cannot be baked at build
# time. Keep a static CJK fallback font in application rodata: ui_apps is only
# 1 MB and must stay dedicated to the compiled GSP bundle.
gsp_enable_freetype()
target_add_binary_data(${COMPONENT_LIB}
    "ui/fonts/NotoSansSC-Regular-dynamic.ttf" BINARY
    RENAME_TO "assistant_chat_font" ALIGN 16)

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/gsp_bundle.cmake")
mosaico_gsp_add_ui_bundle_scenes(${COMPONENT_LIB} ${mosaico_ui_bundle_scenes})
