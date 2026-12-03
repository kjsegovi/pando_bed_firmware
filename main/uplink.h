#pragma once
#include <stdbool.h>
// Posts a reading every 10 s once configured. Registers the `cloud` console command.
void uplink_start(bool storage_ok);
void uplink_device_id(char out[65]);  // "" when not set
void uplink_claim_code(char out[10]); // "" when not set
