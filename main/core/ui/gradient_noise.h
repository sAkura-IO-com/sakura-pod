#pragma once

#include <stdint.h>

#define GRADIENT_NOISE_SIZE 256

extern const uint8_t gradient_noise[GRADIENT_NOISE_SIZE * GRADIENT_NOISE_SIZE];

static inline uint8_t gradient_noise_sample(unsigned channel, unsigned x, unsigned y)
{
    static const uint8_t offsets[3][2] = {{0, 0}, {73, 151}, {181, 67}};
    const unsigned sx = (x + offsets[channel][0]) & (GRADIENT_NOISE_SIZE - 1);
    const unsigned sy = (y + offsets[channel][1]) & (GRADIENT_NOISE_SIZE - 1);
    return gradient_noise[sy * GRADIENT_NOISE_SIZE + sx];
}
