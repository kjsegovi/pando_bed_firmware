#include "nau7802.h"
#include "sensor_math.h"
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TRY(call) do { esp_err_t e_ = (call); if (e_ != ESP_OK) return e_; } while (0)
#define PU_CTRL 0x00
#define CTRL1 0x01
#define CTRL2 0x02
static void pause_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms) + 1); }
static esp_err_t rd(sensor_bus_t *b, uint8_t reg, uint8_t *data, size_t n)
{
    return i2c_master_transmit_receive(b->adc, &reg, 1, data, n, 100);
}
static esp_err_t wr(sensor_bus_t *b, uint8_t reg, uint8_t value)
{
    uint8_t data[] = {reg, value};
    return i2c_master_transmit(b->adc, data, sizeof(data), 100);
}
static esp_err_t update(sensor_bus_t *b, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t old;
    TRY(rd(b, reg, &old, 1));
    return wr(b, reg, (old & ~mask) | value);
}
static esp_err_t wait_bit(sensor_bus_t *b, uint8_t reg, uint8_t bit, bool set, int ms)
{
    int64_t deadline = esp_timer_get_time() + ms * 1000LL;
    do {
        uint8_t v;
        TRY(rd(b, reg, &v, 1));
        if (!!(v & bit) == set) return ESP_OK;
        pause_ms(10);
    } while (esp_timer_get_time() < deadline);
    return ESP_ERR_TIMEOUT;
}
esp_err_t sensor_select(sensor_bus_t *b, int channel)
{
    if (channel < -1 || channel > 7) return ESP_ERR_INVALID_ARG;
    uint8_t mask = channel < 0 ? 0 : (1U << channel);
    // Never enable two fixed-address ADCs at once.
    return i2c_master_transmit(b->mux, &mask, 1, 100);
}
esp_err_t sensor_bus_init(sensor_bus_t *b)
{
    if (CONFIG_PANDO_SDA == CONFIG_PANDO_SCL ||
        CONFIG_PANDO_POWER == CONFIG_PANDO_SDA || CONFIG_PANDO_POWER == CONFIG_PANDO_SCL)
        return ESP_ERR_INVALID_ARG;
    if (CONFIG_PANDO_POWER >= 0) {
        TRY(gpio_set_direction(CONFIG_PANDO_POWER, GPIO_MODE_OUTPUT));
        TRY(gpio_set_level(CONFIG_PANDO_POWER, 1));
        pause_ms(100);
    }
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0, .sda_io_num = CONFIG_PANDO_SDA,
        .scl_io_num = CONFIG_PANDO_SCL, .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = false,
    };
    TRY(i2c_new_master_bus(&cfg, &b->bus));
    i2c_device_config_t dev = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CONFIG_PANDO_MUX_ADDRESS, .scl_speed_hz = 100000};
    TRY(i2c_master_bus_add_device(b->bus, &dev, &b->mux));
    dev.device_address = 0x2a;
    TRY(i2c_master_bus_add_device(b->bus, &dev, &b->adc));
    return ESP_OK; // A missing mux is diagnosed by scan; console remains usable.
}
esp_err_t sensor_init(sensor_bus_t *b, int channel)
{
    TRY(sensor_select(b, channel));
    TRY(i2c_master_probe(b->bus, 0x2a, 100));
    TRY(wr(b, PU_CTRL, 0x01)); // Register reset
    pause_ms(10);
    TRY(wr(b, PU_CTRL, 0x02)); // Digital power, reset released
    TRY(wait_bit(b, PU_CTRL, 0x08, true, 1000));
    uint8_t rev;
    TRY(rd(b, 0x1f, &rev, 1));
    if ((rev & 0x0f) != 0x0f) return ESP_ERR_INVALID_RESPONSE;
    TRY(wr(b, CTRL1, (5 << 3) | 7)); // 3.0 V LDO, gain 128
    TRY(wr(b, CTRL2, 0)); // AIN1, 10 SPS, internal calibration mode
    TRY(update(b, PU_CTRL, 0x84, 0x84)); // Internal LDO + analog power
    TRY(update(b, 0x15, 0x30, 0x30)); // ADC chopper configuration
    TRY(update(b, 0x1b, 0x40, 0)); // Low ESR capacitor mode
    TRY(update(b, 0x1c, 0x80, 0x80)); // PGA capacitor; only AIN1 is used
    pause_ms(600);
    TRY(update(b, PU_CTRL, 0x10, 0x10)); // Start conversions
    TRY(update(b, CTRL2, 0x07, 0x04)); // Start internal offset calibration
    // CALS is high while busy and clears when complete (datasheet section 8.6).
    TRY(wait_bit(b, CTRL2, 0x04, false, 2000));
    uint8_t ctrl;
    TRY(rd(b, CTRL2, &ctrl, 1));
    if (ctrl & 0x08) return ESP_ERR_INVALID_STATE;
    // Discard settling conversions after calibration.
    for (int i = 0; i < 5; ++i) {
        uint8_t data[3];
        TRY(wait_bit(b, PU_CTRL, 0x20, true, 1000));
        TRY(rd(b, 0x12, data, 3));
    }
    return ESP_OK;
}
esp_err_t sensor_read(sensor_bus_t *b, int channel, int32_t *raw)
{
    TRY(sensor_select(b, channel));
    uint8_t ready, data[3];
    TRY(rd(b, PU_CTRL, &ready, 1));
    if (!(ready & 0x20)) return ESP_ERR_NOT_FINISHED;
    TRY(rd(b, 0x12, data, 3));
    *raw = sensor_decode(data);
    return ESP_OK;
}

void sensor_diagnose(sensor_bus_t *b, int channel, sensor_diagnostic_t *d)
{
    *d = (sensor_diagnostic_t){
        .select_error = ESP_ERR_NOT_FINISHED, .readback_error = ESP_ERR_NOT_FINISHED,
        .probe_error = ESP_ERR_NOT_FINISHED, .revision_error = ESP_ERR_NOT_FINISHED,
    };
    d->select_error = sensor_select(b, channel);
    if (d->select_error != ESP_OK) return;
    d->readback_error = i2c_master_receive(b->mux, &d->mux_mask, 1, 100);
    if (d->readback_error != ESP_OK) return;
    uint8_t expected = channel < 0 ? 0 : (1U << channel);
    if (d->mux_mask != expected) {
        d->readback_error = ESP_ERR_INVALID_RESPONSE;
        return;
    }
    d->probe_error = i2c_master_probe(b->bus, 0x2a, 100);
    // This is deliberately independent of the address-only probe.
    d->revision_error = rd(b, 0x1f, &d->revision, 1);
}
