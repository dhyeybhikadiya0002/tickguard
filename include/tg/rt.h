/* Real-time scheduling and small utilities shared by all processes. */
#ifndef TG_RT_H
#define TG_RT_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#define TG_PRIO_SENSOR 60
#define TG_PRIO_MONITOR 55
#define TG_PRIO_SUPERVISOR 40

/* Sets FIFO priority, or normal scheduling when prio is 0. Returns 0 or an errno. */
int tg_rt_set(pthread_t thread, int prio);
/* Locks memory so page faults do not add latency. Returns 0 or an errno. */
int tg_rt_lock_memory(void);
/* Touches stack pages up front for the same reason. */
void tg_rt_prefault_stack(void);

/*
 * Sequence lock: one writer publishes a struct, readers copy it without blocking the writer.
 * Readers retry if a write happened during the copy.
 */
typedef struct {
    _Atomic uint32_t seq;
} tg_seqlock;

static inline void tg_seq_write_begin(tg_seqlock *l) {
    atomic_fetch_add_explicit(&l->seq, 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
}

static inline void tg_seq_write_end(tg_seqlock *l) {
    atomic_thread_fence(memory_order_release);
    atomic_fetch_add_explicit(&l->seq, 1, memory_order_relaxed);
}

static inline void tg_seq_read(tg_seqlock *l, void *dst, const volatile void *src, size_t n) {
    for (;;) {
        uint32_t a = atomic_load_explicit(&l->seq, memory_order_acquire);
        if (a & 1u) continue;
        memcpy(dst, (const void *)src, n);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&l->seq, memory_order_relaxed) == a) return;
    }
}

/* Logging to stderr with a role prefix and time since start. */
void tg_log_init(const char *role);
void tg_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Parses "--name value" style options. Returns the value or NULL. */
const char *tg_arg(int argc, char **argv, const char *name);
int tg_flag(int argc, char **argv, const char *name);

#endif
