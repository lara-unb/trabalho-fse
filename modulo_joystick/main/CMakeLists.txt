idf_component_register(SRCS "controle.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_adc esp_wifi nvs_flash esp_http_client esp_netif esp_event driver)