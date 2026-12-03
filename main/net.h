#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

// Starts Wi-Fi (if credentials are saved) and registers the `wifi` console command.
esp_err_t net_start(bool storage_ok);
bool net_connected(void);
bool net_has_credentials(void);
// While BLE setup runs, its manager owns connecting and the saved network is left alone.
void net_setup_active(bool active);
esp_err_t net_saved_by_setup(const char *ssid, const char *password); // saves, keeps the connection
esp_err_t net_set_credentials(const char *ssid, const char *password); // saves and connects
// Reads a line without echoing it. Returns false on timeout (60 s) or if it is too long.
bool console_read_secret(const char *prompt, char *out, size_t size);
