#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct i2c_master_bus_t *i2c_master_bus_handle_t;
typedef struct i2c_master_dev_t *i2c_master_dev_handle_t;
typedef enum { I2C_ADDR_BIT_LEN_7 } i2c_addr_bit_len_t;
typedef struct { i2c_addr_bit_len_t dev_addr_length; uint16_t device_address; uint32_t scl_speed_hz; } i2c_device_config_t;
static inline esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b, const i2c_device_config_t *c, i2c_master_dev_handle_t *d) { (void)b; (void)c; *d = NULL; return ESP_OK; }
static inline esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { (void)d; return ESP_OK; }
/* The one device read this way is the C6's battery gauge (preview_c6.h). */
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *out, size_t n, uint8_t *in, size_t m, int ms);
