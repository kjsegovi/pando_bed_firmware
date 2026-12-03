#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include <stdio.h>

void app_main(void) {
  // setup gpio pin dirs 
  esp_err_t set_output = gpio_set_direction(GPIO_NUM_7, GPIO_MODE_OUTPUT); 

  if (set_output == ESP_OK) { 
    esp_err_t set_level_out = gpio_set_level(GPIO_NUM_7, 1); 

    if (set_level_out != ESP_OK){
      fprintf(stderr, "set level out has failed\n");
      return; 
    }
  }
  else { 
    fprintf(stderr, "set gpio direction failed\n");
    return; 
  }


  // setting up the zero-init i2c_master_bus_config_t it

  i2c_master_bus_config_t i2c_mst_config = {
    .clk_source = I2C_CLK_SRC_DEFAULT,
    .i2c_port = 0,
    .sda_io_num = GPIO_NUM_3,
    .scl_io_num = GPIO_NUM_4,
    .glitch_ignore_cnt = 7, 
    .flags.enable_internal_pullup = false 
  };

  i2c_master_bus_handle_t bus_handle = NULL;
  esp_err_t bus_status = i2c_new_master_bus(&i2c_mst_config, &bus_handle);
  if (bus_status != ESP_OK) {
    fprintf(stderr, "Error configuring the bus_handle\n");
    return; 
  }

  fprintf(stdout, "gpio and i2c configured. continuing with the app\n"); 

  // setup i2c probe 
  esp_err_t probe_status = i2c_master_probe(bus_handle, 0x70, 100); 
  if (probe_status == ESP_ERR_NOT_FOUND) {
    fprintf(stderr, "No device acked the 0x70 addy\n"); 
    return; 
  }
  else if (probe_status == ESP_ERR_TIMEOUT) {
    fprintf(stderr, "The probe timeout reached. extiting\n"); 
    return; 
  }
  else if (probe_status != ESP_OK) {
    fprintf(stderr, "Unknown error has occurred. Please refer to the dump from monitor.\n"); 
    return; 
  }
  fprintf(stdout, "Probe was ACK succesfully. Continuing...\n"); 


  // setting up communication with nau multiplexers 
  i2c_device_config_t dev_config = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = 0x70, 
    .scl_speed_hz = 100000
  };

  i2c_master_dev_handle_t mult_0_handle = NULL;

  esp_err_t mult_add_status = i2c_master_bus_add_device(bus_handle, &dev_config, &mult_0_handle);
  if (mult_add_status != ESP_OK) {
    fprintf(stderr, "Error adding first mult to handler\n");
    return;
  }

  fprintf(stdout, "First mult added to handler. Continuing...\n");

  while (1) {
    printf("Hello from PandoHealth!\n");
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}