/*
 * tg-sensor: samples the pressure sensor on a fixed period.
 *
 * Two threads:
 *   sample thread  real-time priority. Wakes every period, reads the sensor,
 *                  writes the sample to the shared ring. Never blocks on anyone.
 *   status thread  normal priority. Every 100 ms sends a status to the supervisor.
 *                  It only sends if the sample thread made progress, so a hung
 *                  sample thread stops the heartbeat and the supervisor notices.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tg/ipc.h"
#include "tg/pressure.h"
#include "tg/proto.h"
#include "tg/ring.h"
#include "tg/rt.h"
#include "tg/stats.h"
#include "tg/time.h"

static struct {
    tg_ring_handle ring;
    int64_t period_ns;
    pthread_t thread;

    /* Commands from the status thread to the sample thread. */
    _Atomic int crash;
    _Atomic int hang;
    _Atomic int reset;
    _Atomic int occluded;
    _Atomic int rt_active;
    _Atomic int started;

    /* Counters from the sample thread. */
    _Atomic uint64_t progress;
    _Atomic uint64_t dropped;
    _Atomic uint64_t overruns;
    _Atomic uint64_t artifacts;
    _Atomic uint32_t pressure_now_bits;

    tg_seqlock lock;
    tg_lat_summary summary; /* published under lock */
} g;

static void *sample_thread(void *arg) {
    (void)arg;
    tg_rt_prefault_stack();

    static tg_hist hist;                  /* static: 20 KB, too big for a small stack */
    tg_hist_init(&hist, g.period_ns / 2); /* "late" means more than half a period */
    tg_pressure_sim sim;
    tg_pressure_init(&sim, (uint64_t)getpid() * 2654435761u);

    const double dt = (double)g.period_ns / 1e9;
    int64_t window_max = 0;
    int64_t next_publish = 0;
    uint32_t seq = 0;
    int prev_artifact = 0;
    int64_t next = tg_now_ns() + g.period_ns;

    for (;;) {
        tg_sleep_until(next);
        int64_t wake = tg_now_ns();
        int64_t lat = wake - next;

        if (atomic_load(&g.crash)) abort(); /* fault injection: simulated crash */
        if (atomic_load(&g.hang))
            for (;;)
                pause(); /* fault injection: simulated deadlock */
        if (atomic_exchange(&g.reset, 0)) {
            tg_hist_reset(&hist);
            window_max = 0;
        }

        tg_pressure_sample p = tg_pressure_step(&sim, dt, atomic_load_explicit(&g.occluded, memory_order_relaxed));
        tg_sample s = {
            .seq = seq++,
            .flags = (p.truth > 300.0f ? TG_SAMPLE_TRUTH_OVER : 0u) | (p.artifact ? TG_SAMPLE_ARTIFACT : 0u) |
                     (seq == 1 ? TG_SAMPLE_FIRST : 0u),
            .t_sched_ns = next,
            .t_wake_ns = wake,
            .pressure = p.measured,
            .truth = p.truth,
        };
        if (tg_ring_push(g.ring.ring, &s))
            tg_ring_notify(&g.ring);
        else
            atomic_fetch_add_explicit(&g.dropped, 1, memory_order_relaxed);
        if (p.artifact && !prev_artifact) atomic_fetch_add_explicit(&g.artifacts, 1, memory_order_relaxed);
        prev_artifact = p.artifact;

        tg_hist_add(&hist, lat);
        if (lat > window_max) window_max = lat;
        uint32_t bits;
        memcpy(&bits, &p.truth, sizeof bits);
        atomic_store_explicit(&g.pressure_now_bits, bits, memory_order_relaxed);
        atomic_fetch_add_explicit(&g.progress, 1, memory_order_relaxed);
        atomic_store(&g.started, 1);

        if (wake >= next_publish) {
            tg_seq_write_begin(&g.lock);
            tg_hist_summary(&hist, window_max, &g.summary);
            tg_seq_write_end(&g.lock);
            window_max = 0;
            next_publish = wake + 50 * TG_NS_PER_MS;
        }

        next += g.period_ns;
        int64_t now = tg_now_ns();
        if (now > next) {
            /* Woke too late to make the next period. Skip it rather than catch up in a burst. */
            int64_t missed = (now - next) / g.period_ns + 1;
            next += missed * g.period_ns;
            atomic_fetch_add_explicit(&g.overruns, (uint64_t)missed, memory_order_relaxed);
        }
    }
    return NULL;
}

static void apply_rt(int wanted) {
    int ok = 0;
    if (wanted) ok = tg_rt_set(g.thread, TG_PRIO_SENSOR) == 0;
    if (!ok) tg_rt_set(g.thread, 0);
    if (ok != atomic_load(&g.rt_active)) tg_log("real-time priority %s", ok ? "on (FIFO 60)" : "off");
    atomic_store(&g.rt_active, ok);
}

int main(int argc, char **argv) {
    tg_log_init("sensor");
    const char *id = tg_arg(argc, argv, "--id");
    const char *period = tg_arg(argc, argv, "--period-us");
    if (!id) id = "default";
    g.period_ns = (period ? atoll(period) : 1000) * TG_NS_PER_US;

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

    if (pthread_create(&g.thread, NULL, sample_thread, NULL) != 0) return 1;
    apply_rt(!tg_flag(argc, argv, "--no-rt"));

    /* Wait for the first sample, so "hello" means "producing data". */
    while (!atomic_load(&g.started))
        tg_sleep_ms(1);

    int hello = 1;
    uint64_t last_progress = 0;
    /*
     * A heartbeat needs real progress: at least a quarter of the samples expected in 100 ms.
     * One or two stray samples after a hang must not count as "alive".
     */
    uint64_t need = (uint64_t)(TG_STATUS_PERIOD_MS * TG_NS_PER_MS / g.period_ns / 4);
    if (need < 1) need = 1;
    int64_t last_ok = tg_now_ns();
    int64_t next = tg_now_ns();
    for (;;) {
        uint64_t progress = atomic_load(&g.progress);
        if (progress - last_progress >= need || hello) {
            last_progress = progress;
            tg_status st;
            memset(&st, 0, sizeof st);
            st.hdr.type = TG_MSG_STATUS;
            st.role = TG_ROLE_SENSOR;
            st.hello = (uint8_t)hello;
            st.rt_active = (uint8_t)atomic_load(&g.rt_active);
            st.pid = (int32_t)getpid();
            st.progress = progress;
            st.dropped = atomic_load(&g.dropped);
            st.overruns = atomic_load(&g.overruns);
            st.artifacts = atomic_load(&g.artifacts);
            uint32_t bits = atomic_load(&g.pressure_now_bits);
            memcpy(&st.pressure_now, &bits, sizeof bits);
            st.alarm_latency_ms = -1;
            tg_seq_read(&g.lock, &st.lat, &g.summary, sizeof st.lat);

            tg_status_reply rep;
            int r = tg_send(conn, &st, sizeof st, &rep, sizeof rep, 50);
            if (r >= (int)sizeof rep) {
                hello = 0;
                last_ok = tg_now_ns();
                if (rep.status == -ESRCH) {
                    tg_log("supervisor does not know this process, exiting");
                    return 3;
                }
                atomic_store(&g.occluded, rep.occlusion);
                if (rep.rt_wanted != atomic_load(&g.rt_active)) apply_rt(rep.rt_wanted);
                if (rep.cmds & TG_CMD_RESET_STATS) atomic_store(&g.reset, 1);
                if (rep.cmds & TG_CMD_HANG) atomic_store(&g.hang, 1);
                if (rep.cmds & TG_CMD_CRASH) atomic_store(&g.crash, 1);
            } else if (r == -EPIPE || r == -EBADF || r == -ECONNRESET || r == -ENOTCONN) {
                tg_disconnect(conn);
                conn = tg_connect(name, 100);
            }
        }
        /* Orphan check: without a supervisor, nobody watches us. Stop. */
        if (tg_now_ns() - last_ok > 3 * TG_NS_PER_S) {
            tg_log("supervisor gone, exiting");
            return 2;
        }
        next += TG_STATUS_PERIOD_MS * TG_NS_PER_MS;
        tg_sleep_until(next);
    }
}
