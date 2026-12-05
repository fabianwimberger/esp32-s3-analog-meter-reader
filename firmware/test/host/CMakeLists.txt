# Host unit tests (ESP-IDF "linux" target, no board needed):
#   cd test/host && idf.py --preview set-target linux && idf.py build && ./run.sh
cmake_minimum_required(VERSION 3.22)

# Individual component dirs only: the whole components/ folder would pull
# in hardware-only components that can't build for host.
set(EXTRA_COMPONENT_DIRS
    "../../components/image_pipeline"
    "../../components/classifier_decode"
    "../../components/config_codec"
    "../../components/auth"
    "../../components/auth_codec"
    "../../components/net_mqtt_payload"
    "../../components/meter_reading"
    "../../components/meter_postprocess"
    "../../components/improv_codec"
)
set(TEST_COMPONENTS "image_pipeline classifier_decode config_codec auth auth_codec net_mqtt_payload meter_reading meter_postprocess improv_codec" CACHE STRING "List of components to test")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(esp32_s3_meter_host_tests)
