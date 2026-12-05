idf_component_register(
    SRCS "net_mqtt.c"
    INCLUDE_DIRS "include"
    REQUIRES mqtt config_codec net_mqtt_payload net_wifi cpu_temp esp_app_format esp_hw_support esp_timer
             esp_system
)
