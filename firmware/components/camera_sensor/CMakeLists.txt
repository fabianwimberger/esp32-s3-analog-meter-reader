idf_component_register(
    SRCS "camera_sensor.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__esp32-camera board illumination esp_timer config_store
)
