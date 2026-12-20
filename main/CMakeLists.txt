idf_component_register(
  SRCS
    "main.c"
    "hypex_codec.c"
    "utf8_sanitize.c"
    "web_security.c"
    "power_control.c"
    "usb_driver.c"
    "wifi_manager.c"
    "blind_test.c"
    "diag.c"
    "liveness.c"
    "web_server.c"
    "webhook_http.c"
    "webhook_client.c"
    "webhook.c"
  INCLUDE_DIRS "."
  PRIV_REQUIRES
    app_update
    esp_app_format
    esp_driver_gpio
    esp_event
    esp_http_server
    esp_hw_support
    esp_netif
    esp_pm
    esp_system
    esp_timer
    esp_wifi
    espcoredump
    hal
    json
    lwip
    nvs_flash
    soc
    usb
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)

idf_build_get_property(python PYTHON)
set(web_assets_dir "${CMAKE_CURRENT_BINARY_DIR}/web_assets")
set(gzip_script "${CMAKE_CURRENT_SOURCE_DIR}/../tools/gzip_asset.py")

set(WEB_GZIP_ASSETS
  "index.html"
  "index.css"
  "index.js"
  "settings.html"
  "favicon.ico"
)

foreach(asset IN LISTS WEB_GZIP_ASSETS)
  set(src_file "${CMAKE_CURRENT_SOURCE_DIR}/${asset}")
  set(gz_file "${web_assets_dir}/${asset}.gz")
  add_custom_command(
    OUTPUT "${gz_file}"
    COMMAND "${python}" "${gzip_script}" "${src_file}" "${gz_file}"
    DEPENDS "${src_file}" "${gzip_script}"
    COMMENT "Gzipping web asset ${asset}"
    VERBATIM
  )
  target_add_binary_data(${COMPONENT_LIB} "${gz_file}" BINARY)
endforeach()
