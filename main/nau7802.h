#pragma once
#include "driver/i2c_master.h"
#include <stdint.h>

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t mux, adc;
} sensor_bus_t;

esp_err_t sensor_bus_init(sensor_bus_t *bus);
esp_err_t sensor_select(sensor_bus_t *bus, int channel); // -1 disconnects all
esp_err_t sensor_init(sensor_bus_t *bus, int channel);
esp_err_t sensor_read(sensor_bus_t *bus, int channel, int32_t *raw);

typedef struct {
    uint8_t mux_mask, revision;
    esp_err_t select_error, readback_error, probe_error, revision_error;
} sensor_diagnostic_t;
// Read-only ADC diagnostics, including a register read even if address-only probing fails.
void sensor_diagnose(sensor_bus_t *bus, int channel, sensor_diagnostic_t *result);
