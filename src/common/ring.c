#include "tg/ring.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tg/time.h"

static void make_names(const char *id, tg_ring_handle *h) {
    snprintf(h->shm_name, sizeof h->shm_name, "/tg-%s-ring", id);
    snprintf(h->sem_name, sizeof h->sem_name, "/tg-%s-data", id);
}

static int map(tg_ring_handle *h, int create) {
    int flags = O_RDWR | (create ? O_CREAT | O_TRUNC : 0);
    int fd = shm_open(h->shm_name, flags, 0600);
    if (fd < 0) return -errno;
    if (create && ftruncate(fd, sizeof(tg_ring)) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    void *p = mmap(NULL, sizeof(tg_ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return -errno;
    h->ring = p;
    return 0;
}

int tg_ring_create(const char *id, tg_ring_handle *h) {
    memset(h, 0, sizeof *h);
    make_names(id, h);
    shm_unlink(h->shm_name);
    sem_unlink(h->sem_name);
    int rc = map(h, 1);
    if (rc != 0) return rc;
    tg_ring_init_local(h->ring, 0);
    h->sem = sem_open(h->sem_name, O_CREAT | O_EXCL, 0600, 0);
    if (h->sem == SEM_FAILED) return -errno;
    return 0;
}

int tg_ring_open(const char *id, tg_ring_handle *h) {
    memset(h, 0, sizeof *h);
    make_names(id, h);
    int rc = map(h, 0);
    if (rc != 0) return rc;
    if (h->ring->magic != TG_RING_MAGIC) return -EINVAL;
    h->sem = sem_open(h->sem_name, 0);
    if (h->sem == SEM_FAILED) return -errno;
    return 0;
}

void tg_ring_close(tg_ring_handle *h) {
    if (h->ring) munmap(h->ring, sizeof(tg_ring));
    if (h->sem && h->sem != SEM_FAILED) sem_close(h->sem);
    h->ring = NULL;
    h->sem = NULL;
}

void tg_ring_unlink(tg_ring_handle *h) {
    shm_unlink(h->shm_name);
    sem_unlink(h->sem_name);
}

void tg_ring_init_local(tg_ring *r, uint32_t period_us) {
    memset(r, 0, sizeof *r);
    r->magic = TG_RING_MAGIC;
    r->period_us = period_us;
    atomic_store(&r->head, 0);
    atomic_store(&r->tail, 0);
}

int tg_ring_push(tg_ring *r, const tg_sample *s) {
    uint64_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (head - tail >= TG_RING_N) return 0;
    r->slot[head % TG_RING_N] = *s;
    atomic_store_explicit(&r->head, head + 1, memory_order_release);
    return 1;
}

size_t tg_ring_pop(tg_ring *r, tg_sample *out, size_t max) {
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint64_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t n = 0;
    while (tail != head && n < max) {
        out[n++] = r->slot[tail % TG_RING_N];
        tail++;
    }
    atomic_store_explicit(&r->tail, tail, memory_order_release);
    return n;
}

uint64_t tg_ring_skip_all(tg_ring *r) {
    uint64_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    atomic_store_explicit(&r->tail, head, memory_order_release);
    return head - tail;
}

void tg_ring_notify(tg_ring_handle *h) { sem_post(h->sem); }

int tg_ring_wait(tg_ring_handle *h, int timeout_ms) {
#if defined(__QNX__)
    struct timespec ts = tg_ts_from_ns(tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS);
    for (;;) {
        if (sem_timedwait_monotonic(h->sem, &ts) == 0) return 0;
        if (errno != EINTR) return -1;
    }
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
    struct timespec ts = tg_ts_from_ns(tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS);
    for (;;) {
        if (sem_clockwait(h->sem, CLOCK_MONOTONIC, &ts) == 0) return 0;
        if (errno != EINTR) return -1;
    }
#else
    /* sem_timedwait uses the wall clock. Fine for a timeout, not for timestamps. */
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t ns = (int64_t)now.tv_sec * TG_NS_PER_S + now.tv_nsec + (int64_t)timeout_ms * TG_NS_PER_MS;
    struct timespec ts = tg_ts_from_ns(ns);
    for (;;) {
        if (sem_timedwait(h->sem, &ts) == 0) return 0;
        if (errno != EINTR) return -1;
    }
#endif
}
