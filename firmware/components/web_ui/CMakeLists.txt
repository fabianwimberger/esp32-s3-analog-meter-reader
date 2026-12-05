idf_component_register(
    SRCS "web_ui.c"
    INCLUDE_DIRS "include"
    REQUIRES camera_sensor flow_controller config_store config_codec auth auth_codec illumination
              image_pipeline classifier meter_postprocess cjson esp_http_server esp_timer spi_flash
              net_wifi esp_wifi cpu_temp app_update
    EMBED_TXTFILES "html/setup.html.gz" "html/app.html.gz"
)

# Build-time gzip of the pages (see gzip_pages.py): browsers decode
# Content-Encoding: gzip transparently, saving flash with no firmware
# decompressor. Generated in-place; html/*.gz is gitignored.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(WEB_UI_HTML_DIR ${CMAKE_CURRENT_LIST_DIR}/html)
add_custom_command(
    OUTPUT ${WEB_UI_HTML_DIR}/setup.html.gz ${WEB_UI_HTML_DIR}/app.html.gz
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/gzip_pages.py --dir ${WEB_UI_HTML_DIR}
    DEPENDS ${WEB_UI_HTML_DIR}/setup.html ${WEB_UI_HTML_DIR}/app.html
            ${CMAKE_CURRENT_LIST_DIR}/gzip_pages.py
    VERBATIM)
add_custom_target(web_ui_gz_pages DEPENDS
    ${WEB_UI_HTML_DIR}/setup.html.gz ${WEB_UI_HTML_DIR}/app.html.gz)
add_dependencies(${COMPONENT_LIB} web_ui_gz_pages)
