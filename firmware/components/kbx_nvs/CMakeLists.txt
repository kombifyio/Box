# NVS boot: the one kbx_nvs_init() entry point every component goes through,
# so no early boot caller can bypass encrypted-NVS initialization order.
idf_component_register(
    SRCS "kbx_nvs.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES nvs_flash nvs_sec_provider mbedtls
)
