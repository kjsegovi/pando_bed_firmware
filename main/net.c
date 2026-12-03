#include "net.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "esp_console.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define RETRY_MIN_S 1
#define RETRY_MAX_S 30

static void load_credentials(void);
static bool started, storage, have_credentials;
static volatile bool setup_active;
static volatile bool connected;
static volatile int last_reason;
static int retry_s = RETRY_MIN_S;
static esp_timer_handle_t retry_timer;
static esp_netif_t *netif;

bool net_connected(void) { return connected; }
bool net_has_credentials(void) { return have_credentials; }
void net_setup_active(bool active)
{
    setup_active = active;
    if (active) { esp_timer_stop(retry_timer); return; }
    // The setup manager may have cleared the network and left flash storage on.
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (connected) return;
    load_credentials();
    if (have_credentials) esp_wifi_connect();
}

bool console_read_secret(const char *prompt, char *out, size_t size)
{
    printf("%s (not shown): ", prompt);
    fflush(stdout);
    size_t n = 0;
    bool too_long = false;
    int64_t deadline = esp_timer_get_time() + 60000000LL;
    while (esp_timer_get_time() < deadline) {
        char c;
        if (read(fileno(stdin), &c, 1) != 1) { vTaskDelay(2); continue; }
        if (c == '\r' || c == '\n') {
            if (n == 0 && !too_long) {
                // The Enter that ran the command may still be queued (CRLF).
                if (deadline - esp_timer_get_time() > 59900000LL) continue;
            }
            putchar('\n');
            out[n] = 0;
            if (too_long) puts("Too long.");
            return !too_long;
        }
        if (c == 0x7f || c == 8) { if (n) --n; continue; }
        if (n + 1 < size) out[n++] = c; else too_long = true;
    }
    memset(out, 0, size);
    puts("\nTimed out.");
    return false;
}

static void retry_cb(void *arg)
{
    (void)arg;
    if (have_credentials && !connected && !setup_active) esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        connected = true;
        last_reason = 0;
        retry_s = RETRY_MIN_S;
        printf("wifi: connected\n");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (have_credentials && !setup_active) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        connected = false;
        last_reason = e->reason;
        if (!have_credentials || setup_active) return;
        printf("wifi: disconnected (reason %d), retry in %d s\n", e->reason, retry_s);
        esp_timer_stop(retry_timer);
        esp_timer_start_once(retry_timer, retry_s * 1000000ULL);
        retry_s = retry_s * 2 > RETRY_MAX_S ? RETRY_MAX_S : retry_s * 2;
    }
}

static void apply(const char *ssid, const char *password)
{
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, password, strnlen(password, sizeof(cfg.sta.password)));
    cfg.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    have_credentials = true;
    retry_s = RETRY_MIN_S;
    memset(&cfg, 0, sizeof(cfg));
}

static esp_err_t save(const char *ssid, const char *password)
{
    if (!storage) return ESP_ERR_NVS_NOT_INITIALIZED;
    nvs_handle_t h;
    esp_err_t e = nvs_open("wifi", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_str(h, "ssid", ssid);
    if (e == ESP_OK) e = nvs_set_str(h, "pass", password);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

esp_err_t net_saved_by_setup(const char *ssid, const char *password)
{
    have_credentials = true;
    return save(ssid, password);
}

esp_err_t net_set_credentials(const char *ssid, const char *password)
{
    if (!started) return ESP_ERR_INVALID_STATE;
    size_t s = strlen(ssid), p = strlen(password);
    if (s < 1 || s > 32 || p > 63 || (p && p < 8)) return ESP_ERR_INVALID_ARG;
    if (setup_active) return ESP_ERR_INVALID_STATE;
    esp_err_t e = save(ssid, password);
    // Connect even when saving failed; the caller reports that it won't survive a reboot.
    bool was_connected = connected;
    apply(ssid, password);
    if (was_connected) esp_wifi_disconnect(); // reconnects from the disconnect event
    else { esp_timer_stop(retry_timer); esp_wifi_connect(); }
    return e;
}

static void status(void)
{
    printf("wifi: %s\n", !started ? "not started" : connected ? "connected" : have_credentials ? "not connected" : "no network saved");
    wifi_ap_record_t ap;
    if (connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
        printf("ssid=%s channel=%d rssi=%d dBm\n", (char *)ap.ssid, ap.primary, ap.rssi);
    esp_netif_ip_info_t ip;
    if (connected && netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK) printf("ip=" IPSTR "\n", IP2STR(&ip.ip));
    if (!connected && last_reason) printf("last disconnect reason=%d\n", last_reason);
    printf("heap free=%u min=%u bytes\n", (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
}

static void scan(void)
{
    esp_err_t e = esp_wifi_scan_start(NULL, true);
    if (e != ESP_OK) { printf("Scan failed: %s (try again when not connecting)\n", esp_err_to_name(e)); return; }
    uint16_t n = 20;
    static wifi_ap_record_t ap[20];
    if (esp_wifi_scan_get_ap_records(&n, ap) != ESP_OK) return;
    for (int i = 0; i < n; ++i)
        printf("%-32s ch%-3d %4d dBm %s\n", (char *)ap[i].ssid, ap[i].primary, ap[i].rssi,
               ap[i].authmode == WIFI_AUTH_OPEN ? "open" : "secured");
    puts("2.4 GHz networks only (the ESP32-S3 has no 5 GHz radio).");
}

static int command(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "status")) { status(); return 0; }
    if (!started) { puts("Wi-Fi did not start; see the boot log."); return 1; }
    if (argc == 2 && !strcmp(argv[1], "scan")) { scan(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "forget")) {
        have_credentials = false;
        esp_timer_stop(retry_timer);
        esp_wifi_disconnect();
        wifi_config_t empty = {0};
        esp_wifi_set_config(WIFI_IF_STA, &empty);
        nvs_handle_t h;
        if (storage && nvs_open("wifi", NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
        puts("Network forgotten.");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "set")) {
        char password[64];
        if (!console_read_secret("Password, empty for an open network", password, sizeof(password))) return 1;
        esp_err_t e = net_set_credentials(argv[2], password);
        memset(password, 0, sizeof(password));
        if (e == ESP_ERR_INVALID_ARG) puts("SSID is 1-32 characters; password is empty or 8-63.");
        else if (e == ESP_ERR_INVALID_STATE) puts("Bluetooth setup is running. Run setup stop first.");
        else if (e != ESP_OK) printf("Connecting, but not saved: %s\n", esp_err_to_name(e));
        else puts("Saved. Connecting; check wifi status.");
        return e == ESP_OK ? 0 : 1;
    }
    puts("Use: wifi status|scan|set <ssid>|forget   (quote an SSID with spaces)");
    return 1;
}

static void load_credentials(void)
{
    nvs_handle_t h;
    if (!storage || nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return;
    char ssid[33], pass[65];
    size_t s = sizeof(ssid), p = sizeof(pass);
    if (nvs_get_str(h, "ssid", ssid, &s) == ESP_OK && nvs_get_str(h, "pass", pass, &p) == ESP_OK) apply(ssid, pass);
    nvs_close(h);
    memset(pass, 0, sizeof(pass));
}

esp_err_t net_start(bool storage_ok)
{
    storage = storage_ok;
    const esp_console_cmd_t cmd = {.command = "wifi", .func = command,
        .help = "status | scan | set <ssid> (asks for the password, hidden) | forget"};
    esp_console_cmd_register(&cmd);
    const esp_timer_create_args_t t = {.callback = retry_cb, .name = "wifi_retry"};
    esp_err_t e;
    if ((e = esp_timer_create(&t, &retry_timer)) != ESP_OK) return e;
    if ((e = esp_netif_init()) != ESP_OK) return e;
    if ((e = esp_event_loop_create_default()) != ESP_OK) return e;
    netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = storage_ok ? 1 : 0;
    if ((e = esp_wifi_init(&cfg)) != ESP_OK) return e;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM); // our own NVS namespace holds the credentials
    if ((e = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return e;
    load_credentials();
    if ((e = esp_wifi_start()) != ESP_OK) return e;
    started = true;
    return ESP_OK;
}
