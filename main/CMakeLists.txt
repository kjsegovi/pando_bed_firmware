idf_component_register(SRCS "load_sensors.c" "nau7802.c" "reading.c" "net.c" "uplink.c" "setup.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_i2c esp_driver_gpio esp_timer nvs_flash console
                             esp_wifi esp_netif esp_event esp_http_client mbedtls bt
                             espressif__network_provisioning)
