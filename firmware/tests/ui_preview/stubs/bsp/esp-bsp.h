/* Host preview stub: the C6 AMOLED's board package; preview_c6.h answers. */
#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "lvgl.h"
#define BSP_LCD_H_RES 368
#define BSP_PMU_I2C_ADDRESS 0x34
#define ESP_LVGL_PORT_INIT_CONFIG() { 0 }
typedef struct {
    struct { int task_stack; } lvgl_port_cfg;
    uint32_t buffer_size, trans_size;
    bool double_buffer;
    struct { bool buff_dma, buff_spiram; } flags;
} bsp_display_cfg_t;
lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg);
static inline int bsp_board_get_variant(void) { return 0; }
static inline const char *bsp_board_variant_to_name(int variant) { (void)variant; return "preview"; }
static inline esp_err_t bsp_display_brightness_set(int percent) { (void)percent; return ESP_OK; }
static inline bool bsp_display_lock(uint32_t ms) { (void)ms; return true; }
static inline void bsp_display_unlock(void) {}
static inline lv_indev_t *bsp_display_get_input_dev(void) { return NULL; }
static inline i2c_master_bus_handle_t bsp_i2c_get_handle(void) { return NULL; }
