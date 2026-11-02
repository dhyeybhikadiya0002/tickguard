#include "check.h"
#include "tg/stats.h"
#include "tg/time.h"

static tg_hist h;

static void percentiles_of_1_to_1000(void) {
    tg_hist_init(&h, 500 * TG_NS_PER_US);
    for (int us = 1; us <= 1000; us++)
        tg_hist_add(&h, us * TG_NS_PER_US);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.50), 500);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.99), 990);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.999), 999);
    CHECK_EQ(tg_hist_percentile_us(&h, 1.0), 1000);
    CHECK_EQ(h.over_limit, 500);
    CHECK_EQ(h.max_ns, 1000 * TG_NS_PER_US);
}

static void one_outlier_shows_in_p999_only_when_rare_enough(void) {
    tg_hist_init(&h, TG_NS_PER_MS);
    for (int i = 0; i < 9999; i++)
        tg_hist_add(&h, 20 * TG_NS_PER_US);
    tg_hist_add(&h, 900 * TG_NS_PER_US);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.999), 20); /* 1 in 10 000 is above p99.9 */
    CHECK_EQ(tg_hist_percentile_us(&h, 1.0), 900);
    CHECK_EQ(h.over_limit, 0);
}

static void overflow_is_reported_as_above_range(void) {
    tg_hist_init(&h, TG_NS_PER_MS);
    tg_hist_add(&h, 12 * TG_NS_PER_MS);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.5), TG_HIST_OVER_US);
    CHECK_EQ(h.max_ns, 12 * TG_NS_PER_MS); /* the maximum is still exact */
    CHECK_EQ(h.over_limit, 1);
}

static void negative_values_count_as_zero(void) {
    tg_hist_init(&h, TG_NS_PER_MS);
    tg_hist_add(&h, -5);
    CHECK_EQ(h.fine[0], 1);
}

static void coarse_buckets_split_on_edges(void) {
    tg_hist_init(&h, TG_NS_PER_MS);
    int64_t vals[] = {5, 10, 19, 20, 49, 50, 150, 400, 999, 1000, 4000, 6000};
    for (unsigned i = 0; i < sizeof vals / sizeof vals[0]; i++)
        tg_hist_add(&h, vals[i] * TG_NS_PER_US);
    tg_lat_summary s;
    tg_hist_summary(&h, 77 * TG_NS_PER_US, &s);
    /* <10, <20, <50, <100, <200, <500, <1000, <2000, <5000, >=5000 */
    unsigned expect[TG_COARSE_N] = {1, 2, 2, 1, 1, 1, 1, 1, 1, 1};
    for (int i = 0; i < TG_COARSE_N; i++)
        CHECK_EQ(s.coarse[i], expect[i]);
    CHECK_EQ(s.window_max_us, 77);
    CHECK_EQ(s.count, 12);
}

static void empty_histogram_is_all_zero(void) {
    tg_hist_init(&h, TG_NS_PER_MS);
    CHECK_EQ(tg_hist_percentile_us(&h, 0.99), 0);
}

int main(void) {
    RUN(percentiles_of_1_to_1000);
    RUN(one_outlier_shows_in_p999_only_when_rare_enough);
    RUN(overflow_is_reported_as_above_range);
    RUN(negative_values_count_as_zero);
    RUN(coarse_buckets_split_on_edges);
    RUN(empty_histogram_is_all_zero);
    DONE("stats");
}
