#ifndef XPODS_AUDIO_SOFT_LIMITER_H
#define XPODS_AUDIO_SOFT_LIMITER_H

#include <stdint.h>
#include <math.h>

static inline int16_t wp_soft_limiter_to_pcm16(float sample) {
    const float knee = 0.70794578f; /* -3 dBFS */
    const float headroom = 1.0f - knee;
    const float full_scale = 32767.0f;
    float mag = fabsf(sample);
    if (mag > knee) {
        sample = copysignf(knee + headroom * tanhf((mag - knee) / headroom), sample);
    }
    float v = roundf(sample * full_scale);
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32768.0f) v = -32768.0f;
    return (int16_t)v;
}

#endif /* XPODS_AUDIO_SOFT_LIMITER_H */
