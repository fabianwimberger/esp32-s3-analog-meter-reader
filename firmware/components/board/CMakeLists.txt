# Fixed name "board" so all components can REQUIRES board. ESP-IDF resolves
# REQUIRES in an isolated pass without project variables, so ${BOARD} is
# only dereferenceable here, in the normal configure pass.
idf_component_register(
    SRCS "${CMAKE_SOURCE_DIR}/boards/${BOARD}/board.c"
    INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/boards/${BOARD}/include"
    REQUIRES esp_driver_gpio
)
