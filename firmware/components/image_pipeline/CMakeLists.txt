idf_component_register(
    SRCS "color.c" "warp.c" "resize.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "third_party"
)

# atan2f/cosf/sinf/lroundf: linked implicitly by the embedded toolchain's
# libc, but not by glibc on the host "linux" target -- link explicitly so
# both build.
target_link_libraries(${COMPONENT_LIB} PRIVATE m)

# The vendored stb header is compiled static and only stbir_resize_uint8_linear
# is used; the rest of its API would warn as unused.
set_source_files_properties(resize.c PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")
