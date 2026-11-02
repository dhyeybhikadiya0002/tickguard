#include "tg/stats.h"

#include <string.h>

#include "tg/time.h"

const uint32_t tg_coarse_edges_us[TG_COARSE_N - 1] = {10, 20, 50, 100, 200, 500, 1000, 2000, 5000};

void tg_hist_init(tg_hist *h, int64_t limit_ns) {
    memset(h, 0, sizeof *h);
    h->limit_ns = limit_ns;
}

void tg_hist_reset(tg_hist *h) { tg_hist_init(h, h->limit_ns); }

void tg_hist_add(tg_hist *h, int64_t ns) {
    if (ns < 0) ns = 0;
    int64_t us = ns / TG_NS_PER_US;
    size_t i = us > TG_HIST_MAX_US ? TG_HIST_MAX_US + 1 : (size_t)us;
    h->fine[i]++;
    h->count++;
    if (ns > h->max_ns) h->max_ns = ns;
    if (ns > h->limit_ns) h->over_limit++;
}

uint32_t tg_hist_percentile_us(const tg_hist *h, double p) {
    if (h->count == 0) return 0;
    /* Rank of the sample we need, rounded up. */
    uint64_t rank = (uint64_t)(p * (double)h->count);
    if ((double)rank < p * (double)h->count) rank++;
    if (rank == 0) rank = 1;
    uint64_t seen = 0;
    for (size_t i = 0; i <= TG_HIST_MAX_US; i++) {
        seen += h->fine[i];
        if (seen >= rank) return (uint32_t)i;
    }
    /* In the overflow bucket: only "above 5 ms" is known. */
    return TG_HIST_OVER_US;
}

void tg_hist_summary(const tg_hist *h, int64_t window_max_ns, tg_lat_summary *out) {
    memset(out, 0, sizeof *out);
    out->count = h->count;
    out->over_limit = h->over_limit;
    out->p50_us = tg_hist_percentile_us(h, 0.50);
    out->p99_us = tg_hist_percentile_us(h, 0.99);
    out->p999_us = tg_hist_percentile_us(h, 0.999);
    out->max_us = (uint32_t)(h->max_ns / TG_NS_PER_US);
    out->window_max_us = (uint32_t)(window_max_ns / TG_NS_PER_US);

    size_t b = 0;
    for (size_t i = 0; i <= TG_HIST_MAX_US + 1; i++) {
        /* Bucket b holds values below edge b. Values equal to an edge go up one bucket. */
        while (b < TG_COARSE_N - 1 && i >= tg_coarse_edges_us[b])
            b++;
        out->coarse[b] += h->fine[i];
    }
}
