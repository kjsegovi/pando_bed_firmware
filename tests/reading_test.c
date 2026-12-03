#include "reading.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static reading_t ok(void)
{
    reading_t r = {.seq = 1234, .uptime_ms = 5123456};
    const double kg[4] = {1.04, 1.06, 1.10, 0.98};
    for (int i = 0; i < 4; ++i) r.cells[i] = (cell_t){CELL_OK, kg[i]};
    return r;
}
int main(void)
{
    char out[512];
    reading_t r = ok();
    assert(reading_json(&r, "pando-bed-01", out, sizeof(out)) == (int)strlen(out));
    assert(!strcmp(out, "{\"device_id\":\"pando-bed-01\",\"seq\":1234,\"uptime_ms\":5123456,\"cells\":["
        "{\"ch\":0,\"kg\":1.040,\"state\":\"ok\"},{\"ch\":1,\"kg\":1.060,\"state\":\"ok\"},"
        "{\"ch\":2,\"kg\":1.100,\"state\":\"ok\"},{\"ch\":3,\"kg\":0.980,\"state\":\"ok\"}],\"total_kg\":4.180}"));
    double t;
    assert(reading_total(&r, &t) && fabs(t - 4.18) < 1e-9);
    // One bad cell: its kg and the total are null, never 0.
    for (int s = CELL_STALE; s <= CELL_OFFLINE; ++s) {
        r = ok(); r.cells[2] = (cell_t){(cell_state_t)s, 9.9};
        assert(!reading_total(&r, &t));
        assert(reading_json(&r, "b", out, sizeof(out)) > 0);
        assert(strstr(out, "\"ch\":2,\"kg\":null") && strstr(out, "\"total_kg\":null"));
    }
    r = ok(); r.cells[1].kg = 201;
    assert(reading_json(&r, "b", out, sizeof(out)) > 0 && strstr(out, "\"ch\":1,\"kg\":null,\"state\":\"offline\""));
    r = ok(); r.cells[1].kg = NAN;
    assert(reading_json(&r, "b", out, sizeof(out)) > 0 && !strstr(out, "nan"));
    r = ok();
    for (size_t size = 1; size < 240; ++size) assert(reading_json(&r, "pando-bed-01", out, size) == -1 || strlen(out) < size);
    assert(reading_json(&r, "b", out, 60) == -1);

    static rqueue_t q;
    reading_t got;
    assert(!rqueue_peek(&q, &got));
    for (unsigned i = 1; i <= RQUEUE_LEN + 3; ++i) { r.seq = i; rqueue_push(&q, &r); }
    assert(q.count == RQUEUE_LEN && q.dropped == 3);
    for (unsigned i = 4; i <= RQUEUE_LEN + 3; ++i) { assert(rqueue_peek(&q, &got) && got.seq == i); rqueue_pop(&q); }
    assert(!rqueue_peek(&q, &got));

    bed_mode_t m = {0};
    assert(!mode_step(&m, false, 0, 0));
    assert(!mode_step(&m, true, 0.05, 0));
    assert(mode_step(&m, true, 4.2, 1000));
    assert(mode_step(&m, true, 0.15, 2000));     // hysteresis
    assert(mode_step(&m, true, 0.0, 3000));
    assert(mode_step(&m, false, 0, 100000));     // unknown: unchanged
    assert(!mode_step(&m, true, 0.0, 63000));
    assert(mode_step(&m, true, 4.2, 64000) && mode_step(&m, true, 0, 65000) && mode_step(&m, true, 4.2, 66000));
    assert(mode_step(&m, true, 0, 125999));      // countdown restarted
    puts("PASS: reading JSON, queue and mode");
}
