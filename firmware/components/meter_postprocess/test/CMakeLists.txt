idf_component_register(
    SRC_DIRS "."
    INCLUDE_DIRS "."
    REQUIRES unity meter_postprocess
)

target_link_libraries(${COMPONENT_LIB} PRIVATE m)
