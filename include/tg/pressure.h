/*
 * Simulated pressure sensor on an infusion line.
 *
 * Normal: 80 mmHg, with ripple from the pump strokes and sensor noise.
 * Now and then a short spike, like a patient moving. These must not raise an alarm.
 * Occlusion: the pressure climbs at 600 mmHg/s until about 450 mmHg.
 *
 * Deterministic for a given seed, so tests are repeatable.
 */
#ifndef TG_PRESSURE_H
#define TG_PRESSURE_H

#include <stdint.h>

#define TG_PRESSURE_BASE 80.0
#define TG_PRESSURE_RISE_PER_S 600.0
#define TG_PRESSURE_MAX 450.0

typedef struct {
    double t;
    double occl; /* extra pressure from the occlusion */
    uint64_t rng;
    int spike_left;
    double spike_size;
    double spike_rate; /* chance per sample */
} tg_pressure_sim;

typedef struct {
    float measured;
    float truth;
    int artifact;
} tg_pressure_sample;

void tg_pressure_init(tg_pressure_sim *s, uint64_t seed);
tg_pressure_sample tg_pressure_step(tg_pressure_sim *s, double dt_s, int occluded);

#endif
