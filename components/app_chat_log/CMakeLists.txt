# Bounded conversation transcript shared by the MQTT parser and the UI task.
# No dependency on the cloud client: the composition root copies the text out
# of the parsed message and hands it here.
idf_component_register(SRCS "app_chat_log.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES freertos log)
