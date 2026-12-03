#include "setup.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"
#include "nvs.h"
#include "uplink.h"

#define FW_VERSION "0.1.0"
#define BUTTON_GPIO 0          // the Feather's BOOT button, low when pressed
#define BUTTON_HOLD_MS 3000
#define RETRY_RESET_US 5000000ULL // the app needs time to read the failed status
#define OPEN_FOR_US 600000000ULL // a hand-started setup closes after 10 minutes

static char ssid[33], password[65], pop[9], name[12];
static volatile bool running, saved;
static bool storage;
static esp_timer_handle_t close_timer, retry_timer;
static SemaphoreHandle_t start_lock;

static void on_prov(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    switch (id) {
    case NETWORK_PROV_WIFI_CRED_RECV: {
        const wifi_sta_config_t *c = data;
        // The driver's fields are not always terminated, so copy by length.
        size_t s = strnlen((const char *)c->ssid, sizeof(c->ssid)), p = strnlen((const char *)c->password, sizeof(c->password));
        memcpy(ssid, c->ssid, s); ssid[s] = 0;
        memcpy(password, c->password, p); password[p] = 0;
        printf("setup: got network %s, connecting\n", ssid);
        break;
    }
    case NETWORK_PROV_WIFI_CRED_FAIL:
        puts("setup: that network or password did not work; the phone can try again");
        esp_timer_stop(retry_timer);
        esp_timer_start_once(retry_timer, RETRY_RESET_US);
        break;
    case NETWORK_PROV_WIFI_CRED_SUCCESS:
        printf("setup: connected, saved: %s\n", esp_err_to_name(net_saved_by_setup(ssid, password)));
        memset(password, 0, sizeof(password));
        saved = true;
        break;
    case NETWORK_PROV_END:
        esp_timer_stop(close_timer);
        esp_timer_stop(retry_timer);
        memset(password, 0, sizeof(password));
        network_prov_mgr_deinit(); // so setup can start again without a reboot
        running = false;
        net_setup_active(false);
        puts("setup: finished");
        break;
    default:
        break;
    }
}

// "pando-info": the app reads the bed's id inside the encrypted session.
static esp_err_t info(uint32_t session, const uint8_t *in, ssize_t in_len, uint8_t **out, ssize_t *out_len, void *priv)
{
    (void)session; (void)in; (void)in_len; (void)priv;
    char id[65], text[128];
    uplink_device_id(id);
    int n = snprintf(text, sizeof(text), "{\"device_id\":\"%s\",\"fw\":\"" FW_VERSION "\"}", id);
    *out = malloc(n);
    if (!*out) return ESP_ERR_NO_MEM;
    memcpy(*out, text, n);
    *out_len = n;
    return ESP_OK;
}

// One setup code per bed, kept in NVS so it can be printed on the bed later.
static void load_code(void)
{
    static const char alphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
    nvs_handle_t h = 0;
    size_t n = sizeof(pop);
    bool open = storage && nvs_open("setup", NVS_READWRITE, &h) == ESP_OK;
    if (open && nvs_get_str(h, "code", pop, &n) == ESP_OK && strlen(pop) == 8) { nvs_close(h); return; }
    for (int i = 0; i < 8; ++i) pop[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
    pop[8] = 0;
    if (open) {
        esp_err_t e = nvs_set_str(h, "code", pop);
        if (e == ESP_OK) e = nvs_commit(h);
        if (e != ESP_OK) printf("setup: code not saved: %s\n", esp_err_to_name(e));
        nvs_close(h);
    }
}

static void show_code(void)
{
    char claim[10];
    uplink_claim_code(claim);
    printf("setup: Bluetooth name %s, code %s\n", name, pop);
    // tools/show_qr.swift draws this line as a QR code.
    printf("PANDO-QR {\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"%s%s%s}\n", name, pop,
           claim[0] ? ",\"claim\":\"" : "", claim, claim[0] ? "\"" : "");
}

static void close_cb(void *arg)
{
    (void)arg;
    if (running) network_prov_mgr_stop_provisioning();
}

static void retry_cb(void *arg)
{
    (void)arg;
    if (running) network_prov_mgr_reset_wifi_sm_state_on_failure();
}

static esp_err_t start_locked(void)
{
    if (running) return ESP_ERR_INVALID_STATE;
    static bool hooked;
    if (!hooked) {
        esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, on_prov, NULL);
        const esp_timer_create_args_t t = {.callback = close_cb, .name = "setup_close"};
        const esp_timer_create_args_t r = {.callback = retry_cb, .name = "setup_retry"};
        if (esp_timer_create(&t, &close_timer) != ESP_OK || esp_timer_create(&r, &retry_timer) != ESP_OK) return ESP_ERR_NO_MEM;
        hooked = true;
    }
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(name, sizeof(name), "Pando-%02X%02X", mac[4], mac[5]);
    load_code();
    bool had_network = net_has_credentials();
    saved = false;
    net_setup_active(true);
    // protocomm's security1 prints the session key at INFO.
    esp_log_level_set("security1", ESP_LOG_WARN);
    network_prov_mgr_config_t cfg = {.scheme = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE};
    esp_err_t e = network_prov_mgr_init(cfg);
    if (e == ESP_OK) {
        running = true;
        e = network_prov_mgr_endpoint_create("pando-info");
        if (e == ESP_OK) e = network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_1, pop, name, NULL);
        if (e == ESP_OK) e = network_prov_mgr_endpoint_register("pando-info", info, NULL);
        if (e != ESP_OK) { running = false; network_prov_mgr_deinit(); }
    }
    if (e != ESP_OK) { net_setup_active(false); return e; }
    if (had_network) esp_timer_start_once(close_timer, OPEN_FOR_US);
    show_code();
    return ESP_OK;
}

static esp_err_t start(void)
{
    xSemaphoreTake(start_lock, portMAX_DELAY);
    esp_err_t e = start_locked();
    xSemaphoreGive(start_lock);
    return e;
}

// Holding BOOT for 3 s starts setup, so a paired bed can move to a new network.
static void button_task(void *arg)
{
    (void)arg;
    int held = 0;
    bool armed = true;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (gpio_get_level(BUTTON_GPIO)) { held = 0; armed = true; continue; }
        if ((held += 50) < BUTTON_HOLD_MS || !armed) continue;
        armed = false;
        esp_err_t e = start();
        if (e != ESP_OK && !running) printf("setup: %s\n", esp_err_to_name(e));
    }
}

static int command(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "start")) {
        esp_err_t e = start();
        if (e != ESP_OK) printf("setup: %s\n", running ? "already running" : esp_err_to_name(e));
        return e != ESP_OK;
    }
    if (argc == 2 && !strcmp(argv[1], "stop")) { if (running) network_prov_mgr_stop_provisioning(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "status")) { printf("setup: %s\n", running ? saved ? "done, closing" : "waiting for a phone" : "off"); return 0; }
    if (argc == 2 && !strcmp(argv[1], "qr")) { if (name[0]) show_code(); else puts("Run setup start first."); return 0; }
    puts("Use: setup start|stop|status|qr");
    return 1;
}

void setup_init(bool storage_ok)
{
    storage = storage_ok;
    start_lock = xSemaphoreCreateMutex();
    configASSERT(start_lock);
    const gpio_config_t button = {.pin_bit_mask = 1ULL << BUTTON_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    if (gpio_config(&button) == ESP_OK) xTaskCreate(button_task, "button", 4096, NULL, 3, NULL);
    const esp_console_cmd_t cmd = {.command = "setup", .func = command, .help = "Bluetooth setup: start | stop | status | qr"};
    esp_console_cmd_register(&cmd);
    if (!net_has_credentials()) {
        esp_err_t e = start();
        if (e != ESP_OK) printf("Bluetooth setup did not start: %s\n", esp_err_to_name(e));
    }
}
