idf_component_register(
    SRCS "meter_reading.c"
    INCLUDE_DIRS "include"
)

target_link_libraries(${COMPONENT_LIB} PRIVATE m)
