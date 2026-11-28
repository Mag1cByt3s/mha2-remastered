/* Soft-knee master limiter (runtime/audio_limiter.h): identity below the knee,
 * continuous (no jump at the knee), odd, monotonic and bounded to [-1, 1]. */
#include "audio_limiter.h"
#include <stdio.h>

static int g_fail = 0;

#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); g_fail++; } } while (0)

int main(void) {
    const float t = AUDIO_LIMITER_KNEE;
    const float step = 1.0f / 65536.0f;

    for (float x = -t; x <= t; x += step)
        CHECK(audio_soft_limit(x) == x, "not identity below knee at x=%.6f", x);

    float prev = audio_soft_limit(-8.0f);
    float max_jump = 0.0f;
    for (float x = -8.0f + step; x <= 8.0f; x += step) {
        float y = audio_soft_limit(x);
        CHECK(y >= prev, "not monotonic at x=%.6f (%.7f < %.7f)", x, y, prev);
        CHECK(y >= -1.0f && y <= 1.0f, "out of [-1,1] at x=%.6f: %.7f", x, y);
        CHECK(y == -audio_soft_limit(-x), "not odd at x=%.6f", x);
        if (y - prev > max_jump) max_jump = y - prev;
        prev = y;
    }
    /* Slope is <= 1 everywhere, so no output step may exceed the input step. */
    CHECK(max_jump <= step * 1.001f, "discontinuity: max output step %.7f for input step %.7f", max_jump, step);

    /* Slope 1 at the knee: just above it the curve still tracks the input closely. */
    float d = 1e-3f;
    CHECK(audio_soft_limit(t + d) - t > 0.99f * d, "knee not smooth: f(t+d)-t = %.7f", audio_soft_limit(t + d) - t);
    CHECK(audio_soft_limit(1e30f) <= 1.0f && audio_soft_limit(-1e30f) >= -1.0f, "unbounded for huge input");

    if (g_fail) {
        fprintf(stderr, "test_audio_limiter: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_audio_limiter: OK (max output step %.3g for input step %.3g)\n", max_jump, step);
    return 0;
}
