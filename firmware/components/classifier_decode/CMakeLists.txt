idf_component_register(
    SRCS "classifier_decode.c"
    INCLUDE_DIRS "include"
)

target_link_libraries(${COMPONENT_LIB} PRIVATE m)
