# Shared assistant state: no application dependencies, so any stage can write
# it and the UI/avatar can subscribe without pulling in the cloud client.
idf_component_register(SRCS "app_assistant_state.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES freertos log)
