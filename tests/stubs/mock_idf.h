#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_RESPONSE,
       ESP_ERR_INVALID_STATE, ESP_ERR_NOT_FINISHED, ESP_ERR_NOT_FOUND };
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef struct {
    int i2c_port, sda_io_num, scl_io_num, clk_source, glitch_ignore_cnt;
    struct { bool enable_internal_pullup; } flags;
} i2c_master_bus_config_t;
typedef struct { int dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
#define CONFIG_PANDO_SDA 3
#define CONFIG_PANDO_SCL 4
#define CONFIG_PANDO_POWER 7
#define CONFIG_PANDO_MUX_ADDRESS 0x70
#define I2C_NUM_0 0
#define I2C_CLK_SRC_DEFAULT 0
#define I2C_ADDR_BIT_LEN_7 0
#define GPIO_MODE_OUTPUT 1
#define pdMS_TO_TICKS(ms) (ms)
void vTaskDelay(int ticks);
int64_t esp_timer_get_time(void);
esp_err_t gpio_set_direction(int pin, int mode);
esp_err_t gpio_set_level(int pin, int level);
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *, i2c_master_bus_handle_t *);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t, const i2c_device_config_t *, i2c_master_dev_handle_t *);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t, int, int);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t, const uint8_t *, size_t, int);
esp_err_t i2c_master_receive(i2c_master_dev_handle_t, uint8_t *, size_t, int);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t, const uint8_t *, size_t, uint8_t *, size_t, int);
