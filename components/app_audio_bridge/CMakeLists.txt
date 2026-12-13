idf_component_register(SRCS "app_audio_bridge.c" "audio_geometry.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_codec_dev esp_audio_codec esp_audio_effects esp_timer log
    PRIV_REQUIRES nvs_flash; esp-mosaico-bsp)