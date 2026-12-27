idf_component_register(SRCS "xiaozhi_core.c" "xiaozhi_ota.c" "xiaozhi_ota_parse.c" "xiaozhi_ws.c" "xiaozhi_mqtt.c" "xiaozhi_udp.c"
    "certs/app_crt_bundle.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES app_chat_log esp_http_client esp_websocket_client mqtt cjson esp_system nvs_flash log esp_timer esp_app_format
    PRIV_REQUIRES mbedtls lwip)
