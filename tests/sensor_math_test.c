#include <assert.h>
#include <stdio.h>
#include "sensor_math.h"
int main(void)
{
    const uint8_t zero[] = {0,0,0}, positive[] = {0x7f,0xff,0xff};
    const uint8_t negative[] = {0x80,0,0}, minus_one[] = {0xff,0xff,0xff};
    assert(sensor_decode(zero) == 0);
    assert(sensor_decode(positive) == 8388607);
    assert(sensor_decode(negative) == -8388608);
    assert(sensor_decode(minus_one) == -1);
    assert(sensor_clipped(8388607) && sensor_clipped(-8388608));
    assert(!sensor_clipped(100000));
    double slope = 0;
    assert(sensor_scale(1000, 3000, 2, 10, &slope) && slope == 1000);
    assert((3000-1000)/slope == 2);
    assert(sensor_scale(1000, -1000, 2, 10, &slope) && slope == -1000);
    assert((-1000-1000)/slope == 2);
    assert(!sensor_scale(1000, 1001, 2, 0, &slope));
    assert(!sensor_scale(1000, 2000, 2, 200, &slope));
    assert(!sensor_scale(0, 1000, 0, 0, &slope));
    assert(!sensor_scale(0, 1000, -1, 0, &slope));
    assert(!sensor_scale(0, 1000, NAN, 0, &slope));
    assert(!sensor_scale(0, 1000, INFINITY, 0, &slope));
    assert(!sensor_scale(0, NAN, 1, 0, &slope));
    assert(!sensor_scale(0, 1000, 1, NAN, &slope));
    puts("PASS: signed ADC decoding, clipping, calibration slopes and invalid/noisy inputs");
}
