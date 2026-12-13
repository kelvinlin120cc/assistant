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

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/gsp_bundle.cmake")
mosaico_gsp_add_ui_bundle_scenes(${COMPONENT_LIB} ${mosaico_ui_bundle_scenes})
