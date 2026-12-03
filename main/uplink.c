#include "uplink.h"
#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_console.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "nvs.h"
#include "reading.h"
#include "scale.h"

#define PERIOD_MS 10000
typedef struct { char url[128], device_id[65], secret[128], claim[10]; bool enabled; } config_t;
static config_t config;
static SemaphoreHandle_t lock;         // guards config
static rqueue_t queue;                 // uplink task only
static bed_mode_t mode;
static bool storage;
static volatile int last_status;       // HTTP status, or -esp_err_t
static volatile uint32_t sent, rejected, failed;
static volatile bool auth_failed;

static uint64_t uptime_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

static bool configured(const config_t *c) { return c->enabled && c->url[0] && c->device_id[0] && c->secret[0]; }

// Returns the HTTP status, or a negative esp_err_t if nothing came back.
static int post(const config_t *c, const reading_t *r)
{
    static char body[768], endpoint[160];
    int len = reading_json(r, c->device_id, body, sizeof(body));
    if (len < 0) return -ESP_ERR_INVALID_SIZE;
    snprintf(endpoint, sizeof(endpoint), "%s/v1/readings", c->url);
    esp_http_client_config_t cfg = {.url = endpoint, .method = HTTP_METHOD_POST, .timeout_ms = 8000,
        .disable_auto_redirect = true,
        // Without this a 401 comes back as ESP_ERR_NOT_SUPPORTED and a wrong key looks like a network error.
        .max_authorization_retries = -1};
    if (!strncmp(c->url, "https://", 8)) cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) return -ESP_ERR_NO_MEM;
    esp_http_client_set_header(h, "Content-Type", "application/json");
    esp_http_client_set_header(h, "X-Device-Key", c->secret);
    esp_http_client_set_post_field(h, body, len);
    esp_err_t e = esp_http_client_perform(h);
    // A refused key can end perform() with ESP_FAIL (-1) while the status code is set, so prefer the code.
    int code = esp_http_client_get_status_code(h);
    int status = code >= 100 ? code : e > 0 ? -e : -ESP_ERR_INVALID_RESPONSE;
    esp_http_client_cleanup(h);
    return status;
}

// Sends in order, oldest first. The server reads an out-of-order seq as a reboot.
static void flush(const config_t *c)
{
    reading_t r;
    while (net_connected() && rqueue_peek(&queue, &r)) {
        int s = post(c, &r);
        last_status = s;
        if (s == 202) { rqueue_pop(&queue); sent++; auth_failed = false; continue; }
        if (s == 401 || s == 403) { auth_failed = true; failed++; return; }  // keep; needs a new key
        if (s >= 400 && s < 500 && s != 408 && s != 429) {                   // bad reading: drop it
            printf("uplink: seq %" PRIu64 " refused with %d, dropped\n", r.seq, s);
            rqueue_pop(&queue);
            rejected++;
            continue;
        }
        failed++;
        return; // server or network trouble: keep and try next period
    }
}

static void task(void *arg)
{
    (void)arg;
    uint64_t seq = 0;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(PERIOD_MS));
        config_t c;
        xSemaphoreTake(lock, portMAX_DELAY);
        c = config;
        xSemaphoreGive(lock);
        reading_t r = {.seq = ++seq, .uptime_ms = uptime_ms()};
        scale_snapshot(r.cells);
        double kg = 0;
        bool have = reading_total(&r, &kg);
        bool was = mode.live;
        if (mode_step(&mode, have, kg, uptime_ms()) != was) printf("bed: %s\n", mode.live ? "occupied" : "empty");
        if (!configured(&c)) continue;
        rqueue_push(&queue, &r);
        if (net_connected()) flush(&c);
        memset(c.secret, 0, sizeof(c.secret));
    }
}

void uplink_device_id(char out[65])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    strlcpy(out, config.device_id, 65);
    xSemaphoreGive(lock);
}
void uplink_claim_code(char out[10])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    strlcpy(out, config.claim, 10);
    xSemaphoreGive(lock);
}

static esp_err_t save(void)
{
    if (!storage) return ESP_ERR_NVS_NOT_INITIALIZED;
    nvs_handle_t h;
    esp_err_t e = nvs_open("cloud", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_str(h, "url", config.url);
    if (e == ESP_OK) e = nvs_set_str(h, "id", config.device_id);
    if (e == ESP_OK) e = nvs_set_str(h, "key", config.secret);
    if (e == ESP_OK) e = nvs_set_str(h, "claim", config.claim);
    if (e == ESP_OK) e = nvs_set_u8(h, "on", config.enabled);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

static bool valid_id(const char *s)
{
    if (!*s || strlen(s) > 64) return false;
    for (; *s; ++s) if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-') return false;
    return true;
}

static int command(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "";
    if (!strcmp(cmd, "status") && argc == 2) {
        xSemaphoreTake(lock, portMAX_DELAY);
        printf("url=%s device=%s key=%s posting=%s\n", config.url[0] ? config.url : "(none)",
               config.device_id[0] ? config.device_id : "(none)", config.secret[0] ? "set" : "missing",
               config.enabled ? "on" : "off");
        xSemaphoreGive(lock);
        printf("sent=%" PRIu32 " refused=%" PRIu32 " failed=%" PRIu32 " queued=%u dropped=%u\n",
               sent, rejected, failed, queue.count, queue.dropped);
        int s = last_status;
        if (s > 0) printf("last answer: HTTP %d\n", s);
        else if (s < 0) printf("last answer: none (%s)\n", esp_err_to_name(-s));
        if (auth_failed) puts("The server does not accept this device id and key. Run cloud key.");
        return 0;
    }
    if (!strcmp(cmd, "set") && argc == 4) {
        size_t n = strlen(argv[2]);
        bool https = !strncmp(argv[2], "https://", 8), http = !strncmp(argv[2], "http://", 7);
        if ((!http && !https) || n >= sizeof(config.url) || argv[2][n - 1] == '/' || !valid_id(argv[3])) {
            puts("Use: cloud set <http(s)://host:port, no trailing slash> <device-id>"); return 1;
        }
        xSemaphoreTake(lock, portMAX_DELAY);
        strlcpy(config.url, argv[2], sizeof(config.url));
        strlcpy(config.device_id, argv[3], sizeof(config.device_id));
        esp_err_t e = save();
        xSemaphoreGive(lock);
        printf("Save: %s\n", esp_err_to_name(e));
        if (http) puts("Plain http sends the bed key unencrypted. Home network only.");
        return e != ESP_OK;
    }
    if (!strcmp(cmd, "key") && argc == 2) {
        char key[sizeof(config.secret)];
        if (!console_read_secret("Bed key", key, sizeof(key)) || !key[0]) { puts("Key not changed."); return 1; }
        xSemaphoreTake(lock, portMAX_DELAY);
        strlcpy(config.secret, key, sizeof(config.secret));
        esp_err_t e = save();
        xSemaphoreGive(lock);
        memset(key, 0, sizeof(key));
        auth_failed = false;
        printf("Save: %s\n", esp_err_to_name(e));
        return e != ESP_OK;
    }
    if (!strcmp(cmd, "claim") && argc == 3) {
        // 8 letters or digits; dashes and case don't matter to the server.
        char code[9];
        size_t n = 0;
        const char *p = argv[2];
        for (; *p; ++p) {
            if (*p == '-') continue;
            if (!isalnum((unsigned char)*p) || n == 8) break;
            code[n++] = (char)toupper((unsigned char)*p);
        }
        code[n] = 0;
        if (*p || n != 8) { puts("Use: cloud claim <8-character code from pando-device add>"); return 1; }
        xSemaphoreTake(lock, portMAX_DELAY);
        snprintf(config.claim, sizeof(config.claim), "%.4s-%.4s", code, code + 4);
        esp_err_t e = save();
        xSemaphoreGive(lock);
        printf("Save: %s\n", esp_err_to_name(e));
        return e != ESP_OK;
    }
    if (!strcmp(cmd, "post") && argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
        xSemaphoreTake(lock, portMAX_DELAY);
        config.enabled = !strcmp(argv[2], "on");
        esp_err_t e = save();
        xSemaphoreGive(lock);
        printf("Posting %s (%s)\n", argv[2], esp_err_to_name(e));
        return 0;
    }
    puts("Use: cloud status|set <url> <device-id>|key|claim <code>|post <on|off>");
    return 1;
}

void uplink_start(bool storage_ok)
{
    storage = storage_ok;
    lock = xSemaphoreCreateMutex();
    configASSERT(lock);
    nvs_handle_t h;
    if (storage && nvs_open("cloud", NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(config.url);
        if (nvs_get_str(h, "url", config.url, &n) != ESP_OK) config.url[0] = 0;
        n = sizeof(config.device_id);
        if (nvs_get_str(h, "id", config.device_id, &n) != ESP_OK) config.device_id[0] = 0;
        n = sizeof(config.secret);
        if (nvs_get_str(h, "key", config.secret, &n) != ESP_OK) config.secret[0] = 0;
        n = sizeof(config.claim);
        if (nvs_get_str(h, "claim", config.claim, &n) != ESP_OK) config.claim[0] = 0;
        uint8_t on = 0;
        nvs_get_u8(h, "on", &on);
        config.enabled = on != 0;
        nvs_close(h);
    }
    const esp_console_cmd_t cmd = {.command = "cloud", .func = command,
        .help = "status | set <url> <device-id> | key (asks, hidden) | claim <code> | post <on|off>"};
    esp_console_cmd_register(&cmd);
    configASSERT(xTaskCreate(task, "uplink", 8192, NULL, 4, NULL) == pdPASS);
}
