#pragma once
#include <stdbool.h>
// BLE setup: a phone sends the Wi-Fi name and password over an encrypted session.
// Registers the `setup` console command. Starts by itself when no network is saved.
void setup_init(bool storage_ok);
