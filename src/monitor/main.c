/*
 * tg-monitor: reads samples from the ring, filters them, and raises the occlusion alarm.
 *
 * Two threads, like the sensor:
 *   process thread  real-time priority. Waits on the ring semaphore, processes every sample,
 *                   measures end-to-end latency (scheduled time to processed).
 *   status thread   normal priority. Heartbeat, status and commands, every 100 ms.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tg/detector.h"
#include "tg/ipc.h"
#include "tg/proto.h"
#include "tg/ring.h"
#include "tg/rt.h"
#include "tg/stats.h"
#include "tg/time.h"

#define PRESSURE_Q 256 /* decimated values waiting for the status thread */

static struct {
    tg_ring_handle ring;
    int64_t deadline_ns;
    pthread_t thread;

    _Atomic int crash;
    _Atomic int hang;
    _Atomic int reset;
    _Atomic int ack;
    _Atomic int restore;
    _Atomic int rt_active;

    _Atomic uint64_t progress;
    _Atomic uint64_t loops; /* heartbeat: grows even when no samples arrive */
    _Atomic uint64_t skipped;
    _Atomic uint64_t gaps;
    _Atomic uint64_t raises;
    _Atomic int alarm;
    _Atomic uint32_t latency_bits; /* float ms */
    _Atomic uint32_t pressure_bits;

    /* Decimated filtered pressure for the dashboard: single producer, single consumer. */
    float pq[PRESSURE_Q];
    _Atomic uint32_t pq_head;
    _Atomic uint32_t pq_tail;

    tg_seqlock lock;
    tg_lat_summary summary;
} g;

static uint32_t fbits(float f) {
    uint32_t b;
    memcpy(&b, &f, sizeof b);
    return b;
}

static float bitsf(uint32_t b) {
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}

static void *process_thread(void *arg) {
    (void)arg;
    tg_rt_prefault_stack();

    static tg_hist hist;
    tg_hist_init(&hist, g.deadline_ns);
    tg_detector det;
    tg_detector_init(&det);

    /* Samples written while no monitor was running are stale. Skip them. */
    atomic_store(&g.skipped, tg_ring_skip_all(g.ring.ring));

    int64_t window_max = 0;
    int64_t next_publish = 0;
    int64_t crossed_at = -1; /* scheduled time of the first sample with true pressure over the limit */
    int have_seq = 0;
    uint32_t last_seq = 0;
    unsigned decim = 0;
    tg_sample batch[64];

    for (;;) {
        tg_ring_wait(&g.ring, 20);

        if (atomic_load(&g.crash)) abort();
        if (atomic_load(&g.hang))
            for (;;)
                pause();
        if (atomic_exchange(&g.reset, 0)) {
            tg_hist_reset(&hist);
            window_max = 0;
        }
        if (atomic_exchange(&g.restore, 0)) {
            tg_detector_restore(&det);
            atomic_store(&g.alarm, 1);
        }
        if (atomic_exchange(&g.ack, 0)) {
            if (tg_detector_ack(&det) == TG_DET_CLEARED) {
                atomic_store(&g.alarm, 0);
                crossed_at = -1;
            }
        }

        size_t n;
        while ((n = tg_ring_pop(g.ring.ring, batch, 64)) > 0) {
            for (size_t i = 0; i < n; i++) {
                const tg_sample *s = &batch[i];
                if (s->flags & TG_SAMPLE_FIRST) have_seq = 0; /* new sensor process, new sequence */
                if (have_seq && s->seq != last_seq + 1) atomic_fetch_add(&g.gaps, (uint64_t)(s->seq - last_seq - 1));
                have_seq = 1;
                last_seq = s->seq;

                if (s->flags & TG_SAMPLE_TRUTH_OVER) {
                    if (crossed_at < 0 && !det.alarm) crossed_at = s->t_sched_ns;
                } else if (!det.alarm) {
                    crossed_at = -1; /* went back down before the alarm: not an occlusion */
                }

                int ev = tg_detector_update(&det, s->pressure);
                int64_t done = tg_now_ns();
                if (ev == TG_DET_RAISED) {
                    float ms = crossed_at >= 0 ? (float)((double)(done - crossed_at) / 1e6) : -1.0f;
                    atomic_store(&g.latency_bits, fbits(ms));
                    atomic_fetch_add(&g.raises, 1);
                    atomic_store(&g.alarm, 1);
                }

                int64_t e2e = done - s->t_sched_ns;
                tg_hist_add(&hist, e2e);
                if (e2e > window_max) window_max = e2e;

                if (++decim >= 10) { /* 100 Hz for the dashboard */
                    decim = 0;
                    uint32_t h = atomic_load_explicit(&g.pq_head, memory_order_relaxed);
                    if (h - atomic_load_explicit(&g.pq_tail, memory_order_acquire) < PRESSURE_Q) {
                        g.pq[h % PRESSURE_Q] = det.filtered;
                        atomic_store_explicit(&g.pq_head, h + 1, memory_order_release);
                    }
                }
                atomic_store_explicit(&g.pressure_bits, fbits(det.filtered), memory_order_relaxed);
                atomic_fetch_add_explicit(&g.progress, 1, memory_order_relaxed);
            }
        }

        int64_t now = tg_now_ns();
        if (now >= next_publish) {
            tg_seq_write_begin(&g.lock);
            tg_hist_summary(&hist, window_max, &g.summary);
            tg_seq_write_end(&g.lock);
            window_max = 0;
            next_publish = now + 50 * TG_NS_PER_MS;
        }
        atomic_fetch_add_explicit(&g.loops, 1, memory_order_relaxed);
    }
    return NULL;
}

static void apply_rt(int wanted) {
    int ok = 0;
    if (wanted) ok = tg_rt_set(g.thread, TG_PRIO_MONITOR) == 0;
    if (!ok) tg_rt_set(g.thread, 0);
    if (ok != atomic_load(&g.rt_active)) tg_log("real-time priority %s", ok ? "on (FIFO 55)" : "off");
    atomic_store(&g.rt_active, ok);
}

int main(int argc, char **argv) {
    tg_log_init("monitor");
    const char *id = tg_arg(argc, argv, "--id");
    const char *deadline = tg_arg(argc, argv, "--deadline-us");
    if (!id) id = "default";
    g.deadline_ns = (deadline ? atoll(deadline) : 1000) * TG_NS_PER_US;
    atomic_store(&g.latency_bits, fbits(-1.0f));

    int rc = tg_ring_open(id, &g.ring);
    if (rc) {
        tg_log("cannot open sample ring: %s", strerror(-rc));
        return 1;
    }
    tg_rt_lock_memory();

    char name[64];
    tg_name_supervisor(id, name, sizeof name);
    int conn = tg_connect(name, 2000);
    if (conn < 0) {
        tg_log("cannot reach supervisor: %s", strerror(-conn));
        return 1;
    }

    /* Ask the supervisor first: was an alarm active before this process started? */
    tg_status st;
    tg_status_reply rep;
    memset(&st, 0, sizeof st);
    st.hdr.type = TG_MSG_STATUS;
    st.role = TG_ROLE_MONITOR;
    st.hello = 1;
    st.pid = (int32_t)getpid();
    st.alarm_latency_ms = -1;
    if (tg_send(conn, &st, sizeof st, &rep, sizeof rep, 500) >= (int)sizeof rep && rep.restore_alarm) {
        atomic_store(&g.restore, 1);
        tg_log("restoring an alarm that was active before restart");
    }

    if (pthread_create(&g.thread, NULL, process_thread, NULL) != 0) return 1;
    apply_rt(!tg_flag(argc, argv, "--no-rt"));

    uint64_t last_loops = 0;
    uint64_t last_raises = 0;
    int64_t last_ok = tg_now_ns();
    int64_t next = tg_now_ns() + TG_STATUS_PERIOD_MS * TG_NS_PER_MS;
    for (;;) {
        tg_sleep_until(next);
        next += TG_STATUS_PERIOD_MS * TG_NS_PER_MS;

        /* The process thread loops at least every 20 ms, so about 5 times per status.
           Fewer than 2 new loops means it is stuck. */
        uint64_t loops = atomic_load(&g.loops);
        if (loops - last_loops < 2) {
            if (tg_now_ns() - last_ok > 3 * TG_NS_PER_S) return 2;
            continue;
        }
        last_loops = loops;

        memset(&st, 0, sizeof st);
        st.hdr.type = TG_MSG_STATUS;
        st.role = TG_ROLE_MONITOR;
        st.rt_active = (uint8_t)atomic_load(&g.rt_active);
        st.pid = (int32_t)getpid();
        st.progress = atomic_load(&g.progress);
        st.dropped = atomic_load(&g.skipped);
        st.gaps = atomic_load(&g.gaps);
        st.alarm_active = (uint8_t)atomic_load(&g.alarm);
        st.alarm_raises = atomic_load(&g.raises);
        st.alarm_latency_ms = st.alarm_raises != last_raises ? bitsf(atomic_load(&g.latency_bits)) : -1.0f;
        st.pressure_now = bitsf(atomic_load(&g.pressure_bits));
        uint32_t t = atomic_load_explicit(&g.pq_tail, memory_order_relaxed);
        uint32_t h = atomic_load_explicit(&g.pq_head, memory_order_acquire);
        if (h - t > TG_PRESSURE_PER_STATUS) t = h - TG_PRESSURE_PER_STATUS; /* keep the newest */
        while (t != h)
            st.pressure[st.n_pressure++] = g.pq[t++ % PRESSURE_Q];
        atomic_store_explicit(&g.pq_tail, t, memory_order_release);
        tg_seq_read(&g.lock, &st.lat, &g.summary, sizeof st.lat);

        int r = tg_send(conn, &st, sizeof st, &rep, sizeof rep, 50);
        if (r >= (int)sizeof rep) {
            last_ok = tg_now_ns();
            last_raises = st.alarm_raises;
            if (rep.status == -ESRCH) {
                tg_log("supervisor does not know this process, exiting");
                return 3;
            }
            if (rep.rt_wanted != atomic_load(&g.rt_active)) apply_rt(rep.rt_wanted);
            if (rep.cmds & TG_CMD_RESET_STATS) atomic_store(&g.reset, 1);
            if (rep.cmds & TG_CMD_ACK_ALARM) atomic_store(&g.ack, 1);
            if (rep.cmds & TG_CMD_HANG) atomic_store(&g.hang, 1);
            if (rep.cmds & TG_CMD_CRASH) atomic_store(&g.crash, 1);
        } else if (r == -EPIPE || r == -EBADF || r == -ECONNRESET || r == -ENOTCONN) {
            tg_disconnect(conn);
            conn = tg_connect(name, 100);
        }
        if (tg_now_ns() - last_ok > 3 * TG_NS_PER_S) {
            tg_log("supervisor gone, exiting");
            return 2;
        }
    }
}
