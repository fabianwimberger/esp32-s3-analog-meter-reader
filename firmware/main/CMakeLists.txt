idf_component_register(
    SRCS "main.c"
    REQUIRES board camera_sensor flow_controller config_store illumination web_ui net_mqtt
              net_wifi improv time_sync net_tftp app_update nvs_flash esp_hw_support cpu_temp
)
