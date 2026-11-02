/* Monotonic time helpers. All times are nanoseconds on CLOCK_MONOTONIC. */
#ifndef TG_TIME_H
#define TG_TIME_H

#include <stdint.h>
#include <time.h>

#define TG_NS_PER_US 1000LL
#define TG_NS_PER_MS 1000000LL
#define TG_NS_PER_S 1000000000LL

static inline int64_t tg_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * TG_NS_PER_S + ts.tv_nsec;
}

static inline struct timespec tg_ts_from_ns(int64_t ns) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / TG_NS_PER_S);
    ts.tv_nsec = (long)(ns % TG_NS_PER_S);
    return ts;
}

/* Sleeps until an absolute monotonic time. Restarts after signals. */
void tg_sleep_until(int64_t ns);

void tg_sleep_ms(int ms);

#endif
