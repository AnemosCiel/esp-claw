# IDF resolves component dependencies before sdkconfig is available.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME)
    idf_component_register(
        SRC_DIRS "." "audio" "net" "config"
        INCLUDE_DIRS "include" "config"
        PRIV_INCLUDE_DIRS "audio" "net" "../../boards/espressif/esp32_s31_coreboard1"
        PRIV_REQUIRES nvs_flash esp_timer esp_event esp_netif mbedtls tcp_transport
                      esp_driver_i2c esp_driver_i2s esp_driver_gpio
    )
else()
    idf_component_register()
endif()
