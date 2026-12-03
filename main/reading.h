#pragma once
// The JSON the backend accepts (NewReading). No ESP-IDF includes, so it is host-testable.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { CELL_OK, CELL_STALE, CELL_UNTARED, CELL_UNCALIBRATED, CELL_OFFLINE } cell_state_t;
typedef struct { cell_state_t state; double kg; } cell_t; // kg only valid when CELL_OK
typedef struct {
    uint64_t seq, uptime_ms;
    cell_t cells[4];
} reading_t;

// Sum of the cells. Returns false (no total) unless all four are usable.
bool reading_total(const reading_t *r, double *kg);
// Returns the length, or -1 if it does not fit. Cells outside +-200 kg become offline.
int reading_json(const reading_t *r, const char *device_id, char *out, size_t size);

// Fixed ring of readings waiting to be sent. When full, the oldest is dropped.
#define RQUEUE_LEN 64
typedef struct { reading_t item[RQUEUE_LEN]; unsigned head, count, dropped; } rqueue_t;
void rqueue_push(rqueue_t *q, const reading_t *r);
bool rqueue_peek(const rqueue_t *q, reading_t *r);
void rqueue_pop(rqueue_t *q);

// live = something on the bed. Unusable weight keeps the last answer.
// Only reports; deep sleep is a later step.
#define MODE_ON_KG 0.2
#define MODE_OFF_KG 0.1
#define MODE_IDLE_AFTER_MS 60000
typedef struct { bool live, has_empty; uint64_t empty_since_ms; } bed_mode_t;
bool mode_step(bed_mode_t *m, bool have_kg, double kg, uint64_t now_ms); // true = live
