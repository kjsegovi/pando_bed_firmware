#include "reading.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>

static const char *const state_name[] = {"ok", "stale", "untared", "uncalibrated", "offline"};

static bool cell_usable(const cell_t *c)
{
    return c->state == CELL_OK && isfinite(c->kg) && fabs(c->kg) <= 200.0;
}

bool reading_total(const reading_t *r, double *kg)
{
    double sum = 0;
    for (int i = 0; i < 4; ++i) {
        if (!cell_usable(&r->cells[i])) return false;
        sum += r->cells[i].kg;
    }
    *kg = sum;
    return true;
}

int reading_json(const reading_t *r, const char *device_id, char *out, size_t size)
{
    size_t n;
    int k = snprintf(out, size, "{\"device_id\":\"%s\",\"seq\":%" PRIu64 ",\"uptime_ms\":%" PRIu64 ",\"cells\":[",
                     device_id, r->seq, r->uptime_ms);
    if (k < 0 || (n = (size_t)k) >= size) return -1;
    double sum = 0;
    bool complete = true;
    for (int i = 0; i < 4; ++i) {
        const cell_t *c = &r->cells[i];
        if (cell_usable(c)) {
            sum += round(c->kg * 1000) / 1000;
            k = snprintf(out + n, size - n, "%s{\"ch\":%d,\"kg\":%.3f,\"state\":\"ok\"}", i ? "," : "", i, c->kg);
        } else {
            complete = false;
            // An out-of-range or non-finite cell is not a usable reading.
            const char *st = c->state == CELL_OK ? "offline" : state_name[c->state];
            k = snprintf(out + n, size - n, "%s{\"ch\":%d,\"kg\":null,\"state\":\"%s\"}", i ? "," : "", i, st);
        }
        if (k < 0 || (n += (size_t)k) >= size) return -1;
    }
    k = complete ? snprintf(out + n, size - n, "],\"total_kg\":%.3f}", sum)
                 : snprintf(out + n, size - n, "],\"total_kg\":null}");
    if (k < 0 || (n += (size_t)k) >= size) return -1;
    return (int)n;
}

void rqueue_push(rqueue_t *q, const reading_t *r)
{
    if (q->count == RQUEUE_LEN) { rqueue_pop(q); q->dropped++; }
    q->item[(q->head + q->count++) % RQUEUE_LEN] = *r;
}
bool rqueue_peek(const rqueue_t *q, reading_t *r)
{
    if (!q->count) return false;
    *r = q->item[q->head];
    return true;
}
void rqueue_pop(rqueue_t *q)
{
    if (!q->count) return;
    q->head = (q->head + 1) % RQUEUE_LEN;
    q->count--;
}

bool mode_step(bed_mode_t *m, bool have_kg, double kg, uint64_t now_ms)
{
    if (!have_kg) return m->live;         // unknown: change nothing
    if (kg >= MODE_ON_KG) { m->live = true; m->has_empty = false; return true; }
    if (kg > MODE_OFF_KG) return m->live; // hysteresis
    if (!m->live) return false;
    if (!m->has_empty) { m->has_empty = true; m->empty_since_ms = now_ms; }
    if (now_ms - m->empty_since_ms >= MODE_IDLE_AFTER_MS) { m->live = false; m->has_empty = false; }
    return m->live;
}
