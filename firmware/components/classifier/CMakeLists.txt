idf_component_register(
    SRCS "classifier.cc"
    INCLUDE_DIRS "include"
    REQUIRES espressif__esp-tflite-micro classifier_decode
)
