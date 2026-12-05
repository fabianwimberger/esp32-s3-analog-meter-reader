idf_component_register(
    SRCS "net_mqtt_payload.c"
    INCLUDE_DIRS "include"
)

target_link_libraries(${COMPONENT_LIB} PRIVATE m)
