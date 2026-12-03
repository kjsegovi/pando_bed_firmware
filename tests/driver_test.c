#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "nau7802.h"
static uint8_t regs[32], mask;
static int64_t clock_us;
static int busy_reads;
static bool stuck, cal_error, missing, fail_io, conversion_ready = true;
static bool wrong_mask;
static int mux_token, adc_token;
void vTaskDelay(int ticks) { clock_us += ticks * 1000; }
int64_t esp_timer_get_time(void) { return clock_us; }
esp_err_t gpio_set_direction(int pin, int mode) { assert(pin == 7 && mode == 1); return ESP_OK; }
esp_err_t gpio_set_level(int pin, int level) { assert(pin == 7 && level == 1); return ESP_OK; }
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c, i2c_master_bus_handle_t *b)
{ assert(c->sda_io_num == 3 && c->scl_io_num == 4); *b = &mux_token; return ESP_OK; }
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b, const i2c_device_config_t *c, i2c_master_dev_handle_t *d)
{ (void)b; assert(c->scl_speed_hz == 100000); *d = c->device_address == 0x70 ? &mux_token : &adc_token; return ESP_OK; }
esp_err_t i2c_master_probe(i2c_master_bus_handle_t b, int addr, int timeout)
{ (void)b; (void)timeout; assert(addr == 0x2a); return missing || !mask ? ESP_ERR_NOT_FOUND : ESP_OK; }
esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *v, size_t n, int timeout)
{
    (void)timeout;
    assert(d == &mux_token && n == 1);
    if (fail_io) return ESP_ERR_TIMEOUT;
    *v = wrong_mask ? 0 : mask;
    return ESP_OK;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *v, size_t n, int timeout)
{
    (void)timeout;
    if (fail_io) return ESP_ERR_TIMEOUT;
    if (d == &mux_token) {
        assert(n == 1 && (!v[0] || !(v[0] & (v[0]-1)))); mask = v[0];
    } else {
        assert(d == &adc_token && mask && n == 2);
        if (v[0] == 0 && (v[1] & 1)) memset(regs, 0, sizeof(regs));
        regs[v[0]] = v[0] == 0 ? (v[1] & ~0x28) : v[1];
        if (v[0] == 2 && (v[1] & 4)) busy_reads = 3;
    }
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *r, size_t rn,
                                    uint8_t *v, size_t n, int timeout)
{
    (void)timeout;
    if (fail_io) return ESP_ERR_TIMEOUT;
    assert(d == &adc_token && rn == 1);
    if (!mask) return ESP_ERR_NOT_FOUND;
    if (*r == 0x12) { assert(n == 3); v[0] = 0xff; v[1] = 0xff; v[2] = 0x9c; }
    else {
        assert(n == 1);
        if (*r == 0) *v = regs[0] | 8 | (conversion_ready ? 32 : 0);
        else if (*r == 0x1f) *v = 0x0f;
        else if (*r == 2 && (regs[2] & 4)) {
            if (!stuck && --busy_reads == 0) regs[2] = cal_error ? 8 : 0;
            *v = regs[2];
        } else *v = regs[*r];
    }
    return ESP_OK;
}
int main(void)
{
    sensor_bus_t b = {0};
    assert(sensor_bus_init(&b) == ESP_OK);
    for (int ch = 0; ch < 4; ++ch) {
        assert(sensor_init(&b, ch) == ESP_OK);
        assert(mask == (1 << ch) && busy_reads == 0);
        assert(regs[1] == 0x2f && (regs[0] & 0x96) == 0x96);
        assert((regs[0x15] & 0x30) == 0x30 && (regs[0x1c] & 0x80));
        int32_t raw;
        assert(sensor_read(&b, ch, &raw) == ESP_OK && raw == -100);
    }
    assert(sensor_select(&b, -1) == ESP_OK && mask == 0);
    assert(sensor_select(&b, 8) == ESP_ERR_INVALID_ARG);
    assert(sensor_select(&b, -2) == ESP_ERR_INVALID_ARG);
    int32_t raw = 123;
    conversion_ready = false;
    assert(sensor_read(&b, 0, &raw) == ESP_ERR_NOT_FINISHED && raw == 123);
    conversion_ready = true;
    stuck = true;
    int64_t before = clock_us;
    assert(sensor_init(&b, 0) == ESP_ERR_TIMEOUT && clock_us - before < 4000000);
    stuck = false; cal_error = true;
    assert(sensor_init(&b, 0) == ESP_ERR_INVALID_STATE);
    cal_error = false; missing = true;
    assert(sensor_init(&b, 0) == ESP_ERR_NOT_FOUND);
    missing = false; fail_io = true;
    assert(sensor_read(&b, 0, &raw) == ESP_ERR_TIMEOUT);
    sensor_diagnostic_t diag;
    sensor_diagnose(&b, 0, &diag);
    assert(diag.select_error == ESP_ERR_TIMEOUT && diag.revision_error == ESP_ERR_NOT_FINISHED);
    fail_io = false;
    sensor_diagnose(&b, -1, &diag);
    assert(diag.readback_error == ESP_OK && diag.mux_mask == 0);
    assert(diag.probe_error == ESP_ERR_NOT_FOUND && diag.revision_error == ESP_ERR_NOT_FOUND);
    for (int ch = 0; ch < 8; ++ch) {
        sensor_diagnose(&b, ch, &diag);
        assert(diag.select_error == ESP_OK && diag.readback_error == ESP_OK);
        assert(diag.mux_mask == (1 << ch) && diag.probe_error == ESP_OK);
        assert(diag.revision_error == ESP_OK && diag.revision == 0x0f);
    }
    missing = true; // Address-only probe fails, but the separate register read succeeds.
    sensor_diagnose(&b, 0, &diag);
    assert(diag.probe_error == ESP_ERR_NOT_FOUND && diag.revision_error == ESP_OK);
    wrong_mask = true;
    sensor_diagnose(&b, 0, &diag);
    assert(diag.readback_error == ESP_ERR_INVALID_RESPONSE && diag.revision_error == ESP_ERR_NOT_FINISHED);
    puts("PASS: mux isolation, ADC initialization/calibration/errors, all-off and eight-branch diagnostics, mask mismatch, and independent register reads after failed probes (simulated)");
}
