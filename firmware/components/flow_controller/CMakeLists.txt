idf_component_register(
    SRCS "flow_controller.c"
    INCLUDE_DIRS "include"
    REQUIRES camera_sensor classifier image_pipeline config_codec meter_reading meter_postprocess
              espressif__esp_new_jpeg
              espressif__esp32-camera heap config_store spi_flash esp_timer
)
