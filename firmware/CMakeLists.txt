cmake_minimum_required(VERSION 3.16)

# Board pin map under boards/<name>/, exposed as component "board".
# Override with: idf.py -DBOARD=<name> build
set(BOARD "xiao_s3_sense" CACHE STRING "Board directory under boards/ to build for")

list(APPEND EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/components"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32-s3-meter)

# The app is built for size (sdkconfig.defaults) so two OTA slots fit, but
# inference runs every read: those components get -O2.
foreach(hot espressif__esp-tflite-micro espressif__esp-nn)
    idf_component_get_property(hot_lib ${hot} COMPONENT_LIB)
    target_compile_options(${hot_lib} PRIVATE -O2)
endforeach()
