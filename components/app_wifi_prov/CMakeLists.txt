idf_component_register(SRCS "app_wifi_prov.cpp" "app_wifi_prov_ap_filter.c"
    "app_wifi_prov_saved.c"
    INCLUDE_DIRS "include"
    REQUIRES 78__esp-wifi-connect esp_event nvs_flash log)
