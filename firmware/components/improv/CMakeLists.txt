idf_component_register(
    SRCS "improv.c"
    INCLUDE_DIRS "include"
    REQUIRES improv_codec
    PRIV_REQUIRES esp_driver_usb_serial_jtag esp_app_format config_store net_wifi
)
