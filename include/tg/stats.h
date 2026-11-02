/*
 * Latency histogram with 1 µs buckets up to 5 ms.
 * Owned by one thread. Other threads read a published summary instead.
 */
#ifndef TG_STATS_H
#define TG_STATS_H

#include <stdint.h>

#define TG_HIST_MAX_US 5000
#define TG_HIST_OVER_US (TG_HIST_MAX_US + 1) /* a percentile above the histogram range */
#define TG_COARSE_N 10

/* Upper edges of the coarse buckets, in µs. The last bucket has no upper edge. */
extern const uint32_t tg_coarse_edges_us[TG_COARSE_N - 1];

typedef struct {
    uint32_t fine[TG_HIST_MAX_US + 2]; /* index = µs, last = overflow */
    uint64_t count;
    int64_t max_ns;
    uint64_t over_limit; /* samples above limit_ns */
    int64_t limit_ns;
} tg_hist;

typedef struct {
    uint64_t count;
    uint64_t over_limit;
    uint32_t p50_us;
    uint32_t p99_us;
    uint32_t p999_us;
    uint32_t max_us;
    uint32_t window_max_us; /* largest value since the previous summary */
    uint32_t coarse[TG_COARSE_N];
} tg_lat_summary;

void tg_hist_init(tg_hist *h, int64_t limit_ns);
void tg_hist_reset(tg_hist *h);
void tg_hist_add(tg_hist *h, int64_t ns);

/* Smallest value (µs) such that at least fraction p of samples are at or below it.
   Returns TG_HIST_OVER_US when that value is above 5 ms. */
uint32_t tg_hist_percentile_us(const tg_hist *h, double p);

/* Fills a summary. window_max_ns is the caller's running maximum for the window. */
void tg_hist_summary(const tg_hist *h, int64_t window_max_ns, tg_lat_summary *out);

#endif
