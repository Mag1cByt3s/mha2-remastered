#ifndef MHA2_AUDIO_LIMITER_H
#define MHA2_AUDIO_LIMITER_H

#include <math.h>

/* Soft-knee output limiter for the DirectSound master mix (runtime/win32_dsound.c).
 * Below the knee the signal passes unchanged; above it the excess is compressed with
 * tanh so the curve stays continuous with slope 1 at the knee and approaches +-1.0
 * asymptotically. Kept header-only and SDL-free so tests/ can check the curve. */
#define AUDIO_LIMITER_KNEE 0.85f

static inline float audio_soft_limit(float x) {
    const float t = AUDIO_LIMITER_KNEE;
    if (x > t) return t + (1.0f - t) * tanhf((x - t) / (1.0f - t));
    if (x < -t) return -t - (1.0f - t) * tanhf((-x - t) / (1.0f - t));
    return x;
}

#endif /* MHA2_AUDIO_LIMITER_H */
