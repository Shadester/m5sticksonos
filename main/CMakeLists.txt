idf_component_register(
    SRCS "main.cpp" "wifi.cpp" "sonos.cpp" "didl.cpp" "ui.cpp" "batlog.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_client
                  esp_timer esp_pm driver esp_driver_gpio esp_hw_support
                  hal soc
)
