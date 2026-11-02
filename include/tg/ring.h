/*
 * Sample ring in shared memory, plus a semaphore to wake the reader.
 *
 * One writer (the sensor) and one reader (the monitor). No locks.
 * The writer never blocks: when the ring is full, the sample is dropped and counted.
 * This keeps the sensor on time even if the monitor hangs (REQ-09).
 *
 * The supervisor creates the ring, so it survives restarts of either process.
 */
#ifndef TG_RING_H
#define TG_RING_H

#include <semaphore.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define TG_RING_N 1024u /* about one second at 1 kHz */
#define TG_RING_MAGIC 0x54475247u

enum {
    TG_SAMPLE_TRUTH_OVER = 1u << 0, /* true pressure (no noise) is above the alarm threshold */
    TG_SAMPLE_ARTIFACT = 1u << 1,   /* the simulator added a short spike */
    TG_SAMPLE_FIRST = 1u << 2,      /* first sample from a new sensor process */
};

typedef struct {
    uint32_t seq;
    uint32_t flags;
    int64_t t_sched_ns; /* when the sample was due */
    int64_t t_wake_ns;  /* when the sensor actually woke up */
    float pressure;     /* measured, mmHg */
    float truth;        /* true pressure, for measuring alarm latency */
} tg_sample;

typedef struct {
    uint32_t magic;
    uint32_t period_us;
    char pad0[56];
    _Atomic uint64_t head; /* written by the sensor */
    char pad1[56];
    _Atomic uint64_t tail; /* written by the monitor */
    char pad2[56];
    tg_sample slot[TG_RING_N];
} tg_ring;

typedef struct {
    tg_ring *ring;
    sem_t *sem;
    char shm_name[64];
    char sem_name[64];
} tg_ring_handle;

/* Supervisor: creates (or re-creates) the shared objects. */
int tg_ring_create(const char *id, tg_ring_handle *h);
/* Sensor and monitor: open the existing objects. */
int tg_ring_open(const char *id, tg_ring_handle *h);
void tg_ring_close(tg_ring_handle *h);
/* Supervisor at exit: removes the names. */
void tg_ring_unlink(tg_ring_handle *h);

/* Writer. Returns 1 if stored, 0 if the ring was full. Never blocks. */
int tg_ring_push(tg_ring *r, const tg_sample *s);
/* Reader. Copies up to max samples. Returns how many. */
size_t tg_ring_pop(tg_ring *r, tg_sample *out, size_t max);
/* Reader at startup: drops samples that are already stale. Returns how many. */
uint64_t tg_ring_skip_all(tg_ring *r);

/* Writer wakes the reader. Async-signal-safe. */
void tg_ring_notify(tg_ring_handle *h);
/* Reader waits up to timeout_ms. Returns 0 when woken, -1 on timeout. */
int tg_ring_wait(tg_ring_handle *h, int timeout_ms);

/* Used for testing without shared memory. */
void tg_ring_init_local(tg_ring *r, uint32_t period_us);

#endif
