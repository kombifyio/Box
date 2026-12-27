# Radios: Wi-Fi station with SNTP, and the Bluetooth controller switch.
# kbx_tls: TLS client transport with TLS 1.3 resumption for the voice path.
idf_component_register(
    SRCS "net_wifi.c" "bt_radio.c" "kbx_tls.c"
    INCLUDE_DIRS "include"
    REQUIRES tcp_transport
    PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer kbx_nvs nvs_flash bt esp-tls mbedtls pthread
)
# kbx_tls sets _get_socket and the error container of its transport; both are
# only reachable through tcp_transport's private header.
idf_component_get_property(kbx_tcp_transport_dir tcp_transport COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${kbx_tcp_transport_dir}/private_include")
