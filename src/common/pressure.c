#include "tg/pressure.h"

#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RIPPLE_MMHG 15.0
#define RIPPLE_HZ 1.5
#define NOISE_SIGMA 6.0
#define DECAY_S 0.2

/* xorshift64*: small, fast, and the same on every platform. */
static uint64_t next_u64(uint64_t *x) {
    *x ^= *x >> 12;
    *x ^= *x << 25;
    *x ^= *x >> 27;
    return *x * 2685821657736338717ULL;
}

static double uniform(uint64_t *x) { return (double)(next_u64(x) >> 11) * (1.0 / 9007199254740992.0); }

/* Normal noise from the sum of 12 uniforms. Bounded, so no huge outliers. */
static double gaussish(uint64_t *x) {
    double s = 0;
    for (int i = 0; i < 12; i++)
        s += uniform(x);
    return s - 6.0;
}

void tg_pressure_init(tg_pressure_sim *s, uint64_t seed) {
    s->t = 0;
    s->occl = 0;
    s->rng = seed ? seed : 0x9E3779B97F4A7C15ULL;
    s->spike_left = 0;
    s->spike_size = 0;
    s->spike_rate = 1.0 / 1500.0;
}

tg_pressure_sample tg_pressure_step(tg_pressure_sim *s, double dt_s, int occluded) {
    s->t += dt_s;
    if (occluded) {
        s->occl += TG_PRESSURE_RISE_PER_S * dt_s;
        if (s->occl > TG_PRESSURE_MAX - TG_PRESSURE_BASE) s->occl = TG_PRESSURE_MAX - TG_PRESSURE_BASE;
    } else {
        s->occl -= s->occl * (dt_s / DECAY_S);
        if (s->occl < 0.01) s->occl = 0;
    }

    double truth = TG_PRESSURE_BASE + RIPPLE_MMHG * sin(2 * M_PI * RIPPLE_HZ * s->t) + s->occl;
    double measured = truth + NOISE_SIGMA * gaussish(&s->rng);

    tg_pressure_sample out = {0};
    if (s->spike_left == 0 && uniform(&s->rng) < s->spike_rate) {
        s->spike_left = 1 + (int)(uniform(&s->rng) * 4); /* 1 to 4 samples */
        s->spike_size = 200 + uniform(&s->rng) * 150;    /* 200 to 350 mmHg */
    }
    if (s->spike_left > 0) {
        measured += s->spike_size;
        s->spike_left--;
        out.artifact = 1;
    }
    out.measured = (float)measured;
    out.truth = (float)truth;
    return out;
}
