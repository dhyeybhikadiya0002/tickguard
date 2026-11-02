#include <errno.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include "tg/proto.h"
#include "tg/rt.h"
#include "tg/time.h"

void tg_sleep_until(int64_t ns) {
    struct timespec ts = tg_ts_from_ns(ns);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
    }
}

void tg_sleep_ms(int ms) { tg_sleep_until(tg_now_ns() + (int64_t)ms * TG_NS_PER_MS); }

int tg_rt_set(pthread_t thread, int prio) {
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    if (prio <= 0) return pthread_setschedparam(thread, SCHED_OTHER, &sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(thread, SCHED_FIFO, &sp);
}

int tg_rt_lock_memory(void) { return mlockall(MCL_CURRENT | MCL_FUTURE) == 0 ? 0 : errno; }

void tg_rt_prefault_stack(void) {
    volatile unsigned char buf[64 * 1024];
    for (size_t i = 0; i < sizeof buf; i += 4096)
        buf[i] = 0;
}

static const char *g_role = "tg";
static int64_t g_start;

void tg_log_init(const char *role) {
    g_role = role;
    g_start = tg_now_ns();
}

void tg_log(const char *fmt, ...) {
    char line[512];
    int64_t t = tg_now_ns() - g_start;
    int n = snprintf(line, sizeof line, "[%8.3f] %-10s ", (double)t / 1e9, g_role);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
}

const char *tg_arg(int argc, char **argv, const char *name) {
    for (int i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], name) == 0) return argv[i + 1];
    return NULL;
}

int tg_flag(int argc, char **argv, const char *name) {
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], name) == 0) return 1;
    return 0;
}

void tg_name_supervisor(const char *id, char *out, unsigned cap) { snprintf(out, cap, "tg-%s-supervisor", id); }
