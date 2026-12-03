#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

static inline int32_t sensor_decode(const uint8_t bytes[3])
{
    uint32_t v = ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | bytes[2];
    return (v & 0x800000) ? (int32_t)v - 0x1000000 : (int32_t)v;
}

static inline bool sensor_clipped(int32_t raw)
{
    return raw <= -8388000 || raw >= 8388000;
}

static inline bool sensor_scale(double zero, double loaded, double kg,
                                double noise, double *scale)
{
    double delta = loaded - zero;
    if (!isfinite(kg) || kg <= 0 || !isfinite(delta) || !isfinite(noise) ||
        noise < 0 || fabs(delta) < fmax(100.0, 10.0 * noise)) return false;
    double result = delta / kg;
    if (!isfinite(result) || fabs(result) < 1e-9) return false;
    *scale = result;
    return true;
}
