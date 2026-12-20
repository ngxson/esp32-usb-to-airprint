idf_component_register(SRCS "webdav.c" INCLUDE_DIRS "include"
                       REQUIRES airprint PRIV_REQUIRES esp_http_client mbedtls nvs_flash)
