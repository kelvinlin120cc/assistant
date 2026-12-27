# app_status_ui packs the single ui_apps bundle. Screens that compile their own
# scene (app_wifi_ui) hand it to that owner instead of packing a second bundle.
# Pass the owner through the cache so the hand-off also resolves during IDF's
# requirement-extraction pass, where ordinary component variables are absent.
set(MOSAICO_UI_BUNDLE_OWNER app_status_ui CACHE INTERNAL
    "Component that owns and packs the single ui_apps GSP bundle")

idf_component_register(SRCS "main.c"
    PRIV_REQUIRES app_assistant_state app_chat_log app_config app_display app_status_ui
        app_wifi_ui app_wifi_prov app_xiaozhi_client app_audio_bridge esp_iris
        esp_mosaico_app_recovery esp_mosaico_gsp_bundle esp_mosaico_gsp_iris
        esp-mosaico-bsp mbedtls nvs_flash log)
