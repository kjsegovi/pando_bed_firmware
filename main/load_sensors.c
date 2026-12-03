#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include "sdkconfig.h"
#include "nau7802.h"
#include "sensor_math.h"
#include "net.h"
#include "setup.h"
#include "scale.h"
#include "uplink.h"
#include "esp_console.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CHANNELS CONFIG_PANDO_CHANNELS
#define SAMPLES 30
#define FRESH_US 1000000LL

typedef struct {
    bool online, tared;
    int32_t raw;
    int64_t last_us;
    uint32_t samples, errors;
    double zero, scale, tare_noise;
    esp_err_t fault;
} channel_t;
typedef struct { double mean, sd; int32_t min, max; } stats_t;
// One atomic NVS blob; version changes invalidate incompatible calibrations.
typedef struct { uint32_t version, channels; double scale[4]; } saved_t;
// The last good tare, so a restart doesn't blank the weight. Re-tare after moving or rewiring.
typedef struct { uint32_t version, valid; double zero[4], noise[4]; } saved_tare_t;
static saved_tare_t saved_tare;
static channel_t channels[CHANNELS];
static sensor_bus_t bus;
static SemaphoreHandle_t lock;
static bool streaming;
static bool storage_ok;
static int64_t now(void) { return esp_timer_get_time(); }
static void delay_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms) + 1); }

static bool usable(const channel_t *c)
{
    return c->online && c->last_us && now() - c->last_us < FRESH_US &&
        !sensor_clipped(c->raw);
}
static void apply_saved_tare(channel_t *c, int i)
{
    if (!(saved_tare.valid & (1u << i))) return;
    c->zero = saved_tare.zero[i];
    c->tare_noise = saved_tare.noise[i];
    c->tared = true;
}
static void save_tare(void)
{
    saved_tare.version = 1;
    saved_tare.valid = 0;
    for (int i = 0; i < CHANNELS; ++i) {
        if (!channels[i].tared) continue;
        saved_tare.zero[i] = channels[i].zero;
        saved_tare.noise[i] = channels[i].tare_noise;
        saved_tare.valid |= 1u << i;
    }
    nvs_handle_t h;
    esp_err_t e = storage_ok ? nvs_open("loadcells", NVS_READWRITE, &h) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (e == ESP_OK) {
        e = nvs_set_blob(h, "tare", &saved_tare, sizeof(saved_tare));
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    printf("Tare saved: %s\n", esp_err_to_name(e));
}
static void diagnose_bus(void)
{
    puts("[DEBUG-pando-bus] Reading mux selection and ADC revision; no ADC resets or calibration.");
    for (int ch = -1; ch < 8; ++ch) {
        sensor_diagnostic_t d;
        sensor_diagnose(&bus, ch, &d);
        printf("[DEBUG-pando-bus] branch=%d (-1=all off) select=%s mask=0x%02x readback=%s probe_2a=%s revision_read=%s",
               ch, esp_err_to_name(d.select_error), d.mux_mask, esp_err_to_name(d.readback_error),
               esp_err_to_name(d.probe_error), esp_err_to_name(d.revision_error));
        if (d.revision_error == ESP_OK)
            printf(" revision=0x%02x %s", d.revision,
                   (d.revision & 0x0f) == 0x0f ? "EXPECTED_ID" : "UNEXPECTED_ID");
        putchar('\n');
        if (d.select_error != ESP_OK || d.readback_error != ESP_OK) {
            puts("[DEBUG-pando-bus] Stopped: mux selection could not be verified.");
            break;
        }
        if (ch == -1 && (d.probe_error == ESP_OK || d.revision_error == ESP_OK)) {
            puts("[DEBUG-pando-bus] Stopped: 0x2A responds with every mux branch off; check upstream wiring or mux isolation.");
            break;
        }
    }
    esp_err_t e = sensor_select(&bus, -1);
    printf("[DEBUG-pando-bus] disconnect_all=%s\n", esp_err_to_name(e));
    for (int i = 0; i < CHANNELS; ++i) channels[i].last_us = 0;
}
static void scan(void)
{
    // Reject ADCs wired upstream: an upstream 0x2A would collide with every branch.
    esp_err_t e = sensor_select(&bus, -1);
    if (e == ESP_OK) {
        e = i2c_master_probe(bus.bus, 0x2a, 100);
        if (e == ESP_OK) e = ESP_ERR_INVALID_STATE;
        else if (e == ESP_ERR_NOT_FOUND) e = ESP_OK;
    }
    if (e != ESP_OK) {
        printf("Bus isolation failed: %s. Check mux 0x%02x, power, pull-ups; no ADC may be upstream.\n",
               esp_err_to_name(e), CONFIG_PANDO_MUX_ADDRESS);
    }
    for (int i = 0; i < CHANNELS; ++i) {
        channel_t *c = &channels[i];
        c->tared = false;
        c->last_us = 0;
        c->fault = e == ESP_OK ? sensor_init(&bus, i) : e;
        c->online = c->fault == ESP_OK;
        if (c->online) apply_saved_tare(c, i);
        printf("ch%d: %s (%s)\n", i, c->online ? "ADC initialized" : "OFFLINE",
               esp_err_to_name(c->fault));
    }
    (void)sensor_select(&bus, -1);
    bool any_online = false;
    for (int i = 0; i < CHANNELS; ++i) any_online |= channels[i].online;
    if (any_online) puts("ADC detection does not prove load-cell wiring. Run test, then press each cell.");
    else puts("No ADC initialized. Run load bus for mux/read diagnostics before load-cell tests.");
}
#define RETRY_US 5000000LL
// An ADC that powers up after the Feather, or loses power for a moment, comes back by itself.
// Only that channel is retried, so the others keep their tare. It gets the saved tare back, if any.
static void retry_offline(void)
{
    static int64_t last;
    if (now() - last < RETRY_US) return;
    last = now();
    for (int i = 0; i < CHANNELS; ++i) {
        channel_t *c = &channels[i];
        if (c->online) continue;
        esp_err_t e = sensor_init(&bus, i);
        if (e == ESP_OK) {
            c->online = true;
            c->tared = false;
            c->last_us = 0;
            c->fault = ESP_OK;
            apply_saved_tare(c, i);
            printf("ch%d: ADC back online%s\n", i, c->tared ? ", using the saved tare" : "; tare it again");
        }
    }
    (void)sensor_select(&bus, -1);
}
static void poll_sensors(void)
{
    for (int i = 0; i < CHANNELS; ++i) {
        channel_t *c = &channels[i];
        if (!c->online) continue;
        int32_t raw;
        esp_err_t e = sensor_read(&bus, i, &raw);
        if (e == ESP_OK) {
            c->raw = raw;
            c->last_us = now();
            ++c->samples;
        } else if (e != ESP_ERR_NOT_FINISHED) {
            c->fault = e;
            c->online = false;
            c->last_us = 0;
            c->tared = false;
            ++c->errors;
            printf("FAULT ch%d: %s; retrying every 5 s\n", i, esp_err_to_name(e));
        }
    }
}
static esp_err_t capture(int ch, stats_t *s)
{
    if (!channels[ch].online) return ESP_ERR_INVALID_STATE;
    double mean = 0, m2 = 0;
    s->min = INT32_MAX;
    s->max = INT32_MIN;
    int n = 0;
    int64_t deadline = now() + 8000000;
    // Drain any old conversion before collecting fresh readings.
    int32_t raw;
    esp_err_t e = sensor_read(&bus, ch, &raw);
    if (e != ESP_OK && e != ESP_ERR_NOT_FINISHED) return e;
    while (n < SAMPLES && now() < deadline) {
        e = sensor_read(&bus, ch, &raw);
        if (e == ESP_ERR_NOT_FINISHED) { delay_ms(10); continue; }
        if (e != ESP_OK) return e;
        if (sensor_clipped(raw)) return ESP_ERR_INVALID_RESPONSE;
        if (raw < s->min) s->min = raw;
        if (raw > s->max) s->max = raw;
        double delta = raw - mean;
        mean += delta / ++n;
        m2 += delta * (raw - mean);
        delay_ms(10);
    }
    if (n != SAMPLES) return ESP_ERR_TIMEOUT;
    s->mean = mean;
    s->sd = sqrt(m2 / (n - 1));
    return ESP_OK;
}
static void report(void)
{
    bool complete = true;
    double total = 0;
    printf("time_ms=%" PRId64 "\n", now() / 1000);
    for (int i = 0; i < CHANNELS; ++i) {
        channel_t *c = &channels[i];
        const char *state = !c->online ? "OFFLINE" : !c->last_us || now() - c->last_us >= FRESH_US ?
            "STALE" : sensor_clipped(c->raw) ? "SATURATED" : "RAW_OK";
        printf("ch%d %s raw=%" PRId32 " samples=%" PRIu32 " errors=%" PRIu32,
               i, state, c->raw, c->samples, c->errors);
        if (usable(c) && c->tared && c->scale != 0) {
            double kg = (c->raw - c->zero) / c->scale;
            printf(" kg=%.3f", kg);
            total += kg;
        } else {
            printf(" kg=NA");
            complete = false;
        }
        printf(" tared=%d calibrated=%d fault=%s\n", c->tared, c->scale != 0,
               esp_err_to_name(c->fault));
    }
    if (complete) printf("total_kg=%.3f\n", total);
    else puts("total_kg=NA (every configured sensor must be fresh, tared, calibrated and unclipped)");
}
void scale_snapshot(cell_t cells[4])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < 4; ++i) {
        cells[i] = (cell_t){.state = CELL_OFFLINE};
        if (i >= CHANNELS) continue;
        const channel_t *c = &channels[i];
        if (!c->online) continue;
        if (!c->last_us || now() - c->last_us >= FRESH_US) cells[i].state = CELL_STALE;
        else if (sensor_clipped(c->raw)) cells[i].state = CELL_OFFLINE; // the server has no "saturated"
        else if (!c->tared) cells[i].state = CELL_UNTARED;
        else if (c->scale == 0) cells[i].state = CELL_UNCALIBRATED;
        else { cells[i].state = CELL_OK; cells[i].kg = (c->raw - c->zero) / c->scale; }
    }
    xSemaphoreGive(lock);
}
static bool parse_channel(const char *text, int *ch)
{
    char *end;
    long v = strtol(text, &end, 10);
    if (!*text || *end || v < 0 || v >= CHANNELS) return false;
    *ch = (int)v;
    return true;
}
static int command(int argc, char **argv)
{
    if (argc < 2) { puts("Use: load status|scan|bus|test|tare <0..3|all>|cal <0..3> <kg>|scale <0..3> <counts/kg>|save|stream <on|off>"); return 1; }
    xSemaphoreTake(lock, portMAX_DELAY);
    const char *cmd = argv[1];
    int result = 0;
    if (!strcmp(cmd, "status") && argc == 2) report();
    else if (!strcmp(cmd, "bus") && argc == 2) diagnose_bus();
    else if (!strcmp(cmd, "scan") && argc == 2) scan();
    else if (!strcmp(cmd, "stream") && argc == 3 &&
             (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
        streaming = !strcmp(argv[2], "on");
        printf("Streaming %s\n", streaming ? "on" : "off");
    } else if (!strcmp(cmd, "save") && argc == 2) {
        if (!storage_ok) { puts("NVS unavailable; calibration remains in RAM."); result = 1; }
        else {
            saved_t saved = {.version = 1, .channels = CHANNELS};
            for (int i = 0; i < CHANNELS; ++i) saved.scale[i] = channels[i].scale;
            nvs_handle_t h;
            esp_err_t e = nvs_open("loadcells", NVS_READWRITE, &h);
            if (e == ESP_OK) {
                e = nvs_set_blob(h, "scales", &saved, sizeof(saved));
                if (e == ESP_OK) e = nvs_commit(h);
                nvs_close(h);
            }
            printf("Save: %s\n", esp_err_to_name(e));
            result = e != ESP_OK;
        }
    } else if (!strcmp(cmd, "test") && argc == 2) {
        puts("Keep all cells still. Measuring 30 samples per channel (~3 seconds each)...");
        for (int i = 0; i < CHANNELS; ++i) {
            stats_t s;
            esp_err_t e = capture(i, &s);
            if (e == ESP_OK) printf("ch%d ADC_READ_OK mean=%.1f sd=%.1f min=%" PRId32
                " max=%" PRId32 " span=%" PRId32 " counts\n", i, s.mean, s.sd, s.min, s.max, s.max-s.min);
            else { printf("ch%d TEST_FAILED %s\n", i, esp_err_to_name(e)); result = 1; }
        }
        puts("Next: load stream on; press/release each cell. Confirm its channel changes and returns.");
    } else if (!strcmp(cmd, "tare") && argc == 3) {
        int selected = -1;
        bool all = !strcmp(argv[2], "all");
        if (!all && !parse_channel(argv[2], &selected)) { puts("Invalid channel"); result = 1; }
        else {
            puts("Taring: keep the cells at the intended zero load and still...");
            for (int i = 0; i < CHANNELS; ++i) {
                if (!all && selected != i) continue;
                channel_t *c = &channels[i];
                c->tared = false;
                stats_t s;
                esp_err_t e = capture(i, &s);
                if (e == ESP_OK) {
                    c->zero = s.mean;
                    c->tare_noise = s.sd;
                    c->tared = true;
                    printf("ch%d tared zero=%.1f sd=%.1f counts\n", i, s.mean, s.sd);
                } else { printf("ch%d tare failed: %s\n", i, esp_err_to_name(e)); result = 1; }
            }
            save_tare();
        }
    } else if (!strcmp(cmd, "cal") && argc == 4) {
        int ch;
        char *end;
        double kg = strtod(argv[3], &end);
        if (!parse_channel(argv[2], &ch) || !*argv[3] || *end || !isfinite(kg) || kg <= 0) {
            puts("Use load cal <channel> <positive known mass in kg>"); result = 1;
        } else if (!channels[ch].tared) {
            puts("Tare this channel without the calibration mass first."); result = 1;
        } else {
            stats_t s;
            puts("Measuring known mass: keep it stationary on this cell only...");
            esp_err_t e = capture(ch, &s);
            double scale;
            if (e == ESP_OK && sensor_scale(channels[ch].zero, s.mean, kg,
                fmax(channels[ch].tare_noise, s.sd), &scale)) {
                channels[ch].scale = scale;
                printf("ch%d counts_per_kg=%.6f; remove mass, verify zero and a second known mass; load save to persist.\n", ch, scale);
                if (scale < 0) puts("Negative slope: load decreases counts. Check signal polarity and mounting direction.");
            } else { printf("Calibration rejected: %s (requires unclipped, clear response above noise).\n",
                        e == ESP_OK ? "insufficient signal" : esp_err_to_name(e)); result = 1; }
        }
    } else if (!strcmp(cmd, "scale") && argc == 4) {
        // Sets a factor worked out elsewhere, e.g. a fit over several spots on the plate.
        int ch;
        char *end;
        double v = strtod(argv[3], &end);
        if (!parse_channel(argv[2], &ch) || !*argv[3] || *end || !isfinite(v) || fabs(v) < 1.0) {
            puts("Use load scale <channel> <counts per kg, may be negative>"); result = 1;
        } else {
            channels[ch].scale = v;
            printf("ch%d counts_per_kg=%.1f; load save to keep it.\n", ch, v);
        }
    } else { puts("Unknown command or wrong arguments. Type help."); result = 1; }
    // Long captures pause the sampler. Old data must not appear fresh afterward.
    if (!strcmp(cmd, "test") || !strcmp(cmd, "tare") || !strcmp(cmd, "cal"))
        for (int i = 0; i < CHANNELS; ++i) channels[i].last_us = 0;
    xSemaphoreGive(lock);
    return result;
}
static void load_saved(void)
{
    esp_err_t e = nvs_flash_init();
    storage_ok = e == ESP_OK;
    if (!storage_ok) { printf("NVS unavailable: %s; not erasing existing storage.\n", esp_err_to_name(e)); return; }
    nvs_handle_t h;
    if (nvs_open("loadcells", NVS_READONLY, &h) != ESP_OK) return;
    saved_t saved;
    size_t size = sizeof(saved);
    e = nvs_get_blob(h, "scales", &saved, &size);
    nvs_close(h);
    if (e != ESP_OK || size != sizeof(saved) || saved.version != 1 || saved.channels != CHANNELS) return;
    for (int i = 0; i < CHANNELS; ++i)
        if (isfinite(saved.scale[i]) && fabs(saved.scale[i]) >= 1e-9) channels[i].scale = saved.scale[i];
    puts("Saved scales loaded.");
    if (nvs_open("loadcells", NVS_READONLY, &h) != ESP_OK) return;
    saved_tare_t t;
    size = sizeof(t);
    e = nvs_get_blob(h, "tare", &t, &size);
    nvs_close(h);
    if (e != ESP_OK || size != sizeof(t) || t.version != 1) return;
    for (int i = 0; i < CHANNELS; ++i)
        if (!isfinite(t.zero[i]) || !isfinite(t.noise[i])) t.valid &= ~(1u << i);
    saved_tare = t;
    puts("Saved tare loaded. Run load tare all on the empty bed after moving or rewiring it.");
}
void app_main(void)
{
    puts("\nPandoHealth four load-cell bench firmware (NAU7802 + TCA9548A)");
    printf("SDA=%d SCL=%d POWER=%d mux=0x%02x channels=%d gain=128 rate=10SPS\n",
           CONFIG_PANDO_SDA, CONFIG_PANDO_SCL, CONFIG_PANDO_POWER, CONFIG_PANDO_MUX_ADDRESS, CHANNELS);
    lock = xSemaphoreCreateMutex();
    configASSERT(lock);
    load_saved();
    ESP_ERROR_CHECK(sensor_bus_init(&bus));
    scan();
    esp_console_repl_t *repl;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = "pando>";
    cfg.max_cmdline_length = 256;
    cfg.task_stack_size = 6144;
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&cfg, &repl));
    ESP_ERROR_CHECK(esp_console_register_help_command());
    const esp_console_cmd_t cmd = {.command = "load", .func = command,
        .help = "status | scan | bus | test | tare <channel|all> | cal <channel> <kg> | scale <channel> <counts/kg> | save | stream <on|off>"};
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
    // A radio failure must not take down the sensor console.
    esp_err_t net = net_start(storage_ok);
    if (net != ESP_OK) printf("Wi-Fi did not start: %s\n", esp_err_to_name(net));
    uplink_start(storage_ok); // before setup, which shows the claim code
    if (net == ESP_OK) setup_init(storage_ok);
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
    puts("Type help. Start with load status and load test. Streaming is off for a clean command prompt.");
    int64_t printed = 0;
    while (true) {
        xSemaphoreTake(lock, portMAX_DELAY);
        poll_sensors();
        retry_offline();
        if (streaming && now() - printed >= 500000) { report(); printed = now(); }
        xSemaphoreGive(lock);
        delay_ms(20);
    }
}
