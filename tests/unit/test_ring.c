#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "tg/ring.h"
#include "tg/time.h"

static tg_ring r;

static void push_pop_in_order(void) {
    tg_ring_init_local(&r, 1000);
    for (uint32_t i = 0; i < 10; i++) {
        tg_sample s = {.seq = i};
        CHECK(tg_ring_push(&r, &s));
    }
    tg_sample out[16];
    CHECK_EQ(tg_ring_pop(&r, out, 4), 4);
    CHECK_EQ(out[0].seq, 0);
    CHECK_EQ(out[3].seq, 3);
    CHECK_EQ(tg_ring_pop(&r, out, 16), 6);
    CHECK_EQ(out[5].seq, 9);
    CHECK_EQ(tg_ring_pop(&r, out, 16), 0);
}

static void full_ring_drops_instead_of_blocking(void) {
    tg_ring_init_local(&r, 1000);
    tg_sample s = {0};
    unsigned stored = 0;
    for (unsigned i = 0; i < TG_RING_N + 50; i++)
        stored += (unsigned)tg_ring_push(&r, &s);
    CHECK_EQ(stored, TG_RING_N);
}

static void skip_all_drops_stale(void) {
    tg_ring_init_local(&r, 1000);
    tg_sample s = {0};
    for (int i = 0; i < 300; i++)
        tg_ring_push(&r, &s);
    CHECK_EQ(tg_ring_skip_all(&r), 300);
    tg_sample out[4];
    CHECK_EQ(tg_ring_pop(&r, out, 4), 0);
}

static void wraps_around_many_times(void) {
    tg_ring_init_local(&r, 1000);
    tg_sample out[64];
    uint32_t next = 0, expect = 0;
    int ok = 1;
    for (int round = 0; round < 500; round++) {
        for (int i = 0; i < 37; i++) {
            tg_sample s = {.seq = next++};
            tg_ring_push(&r, &s);
        }
        size_t n;
        while ((n = tg_ring_pop(&r, out, 64)) > 0)
            for (size_t i = 0; i < n; i++)
                ok &= out[i].seq == expect++;
    }
    CHECK(ok);
    CHECK_EQ(expect, next);
}

#define STRESS_N 2000000u
static void *producer(void *arg) {
    (void)arg;
    for (uint32_t i = 0; i < STRESS_N;) {
        tg_sample s = {.seq = i};
        if (tg_ring_push(&r, &s)) i++;
    }
    return NULL;
}

static void two_threads_see_every_sample_in_order(void) {
    tg_ring_init_local(&r, 1000);
    pthread_t t;
    pthread_create(&t, NULL, producer, NULL);
    tg_sample out[128];
    uint32_t expect = 0;
    int ok = 1;
    while (expect < STRESS_N) {
        size_t n = tg_ring_pop(&r, out, 128);
        for (size_t i = 0; i < n; i++)
            ok &= out[i].seq == expect++;
    }
    pthread_join(t, NULL);
    CHECK(ok);
    CHECK_EQ(expect, STRESS_N);
}

static void shared_memory_between_handles(void) {
    char id[32];
    snprintf(id, sizeof id, "unit%d", (int)getpid());
    tg_ring_handle owner, user;
    CHECK_EQ(tg_ring_create(id, &owner), 0);
    CHECK_EQ(tg_ring_open(id, &user), 0);
    tg_sample s = {.seq = 77};
    CHECK(tg_ring_push(user.ring, &s));
    tg_ring_notify(&user);
    CHECK_EQ(tg_ring_wait(&owner, 100), 0);
    tg_sample out;
    CHECK_EQ(tg_ring_pop(owner.ring, &out, 1), 1);
    CHECK_EQ(out.seq, 77);
    int64_t t0 = tg_now_ns();
    CHECK_EQ(tg_ring_wait(&owner, 30), -1); /* nothing posted: times out */
    int64_t waited = (tg_now_ns() - t0) / TG_NS_PER_MS;
    CHECK(waited >= 29 && waited < 200);
    tg_ring_close(&user);
    tg_ring_close(&owner);
    tg_ring_unlink(&owner);
    CHECK(tg_ring_open(id, &user) != 0); /* gone after unlink */
}

int main(void) {
    RUN(push_pop_in_order);
    RUN(full_ring_drops_instead_of_blocking);
    RUN(skip_all_drops_stale);
    RUN(wraps_around_many_times);
    RUN(two_threads_see_every_sample_in_order);
    RUN(shared_memory_between_handles);
    DONE("ring");
}
