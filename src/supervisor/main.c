/*
 * tg-supervisor: starts the sensor and the monitor, watches them, and restarts them.
 *
 * Threads:
 *   main      receives STATUS messages (heartbeats) and replies with commands
 *   reaper    waits for child exits and restarts them
 *   watchdog  kills a child whose heartbeat stopped
 *   http      serves the dashboard and the fault-injection API
 *   burners   optional CPU load at normal priority
 */
#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "http.h"
#include "tg/ipc.h"
#include "tg/proto.h"
#include "tg/ring.h"
#include "tg/rt.h"
#include "tg/time.h"

extern char **environ;

#define WATCHDOG_MS 300       /* three missed heartbeats */
#define START_TIMEOUT_MS 2000 /* a new process must say hello within this */
#define TRACE_N 600           /* 60 s of 100 ms points */
#define PRESS_N 800           /* 8 s at 100 Hz */
#define EVENTS_N 40
#define RECOV_N 24
#define MAX_BURNERS 64

enum ch_state { CH_DOWN, CH_STARTING, CH_RUNNING, CH_HELD };
static const char *state_name[] = {"down", "starting", "running", "held"};

typedef struct {
    const char *name;
    char exe[PATH_MAX];
    enum ch_state state;
    pid_t pid;
    int restarts;
    int64_t t_spawn;
    int64_t t_status;
    int64_t t_hold_until;
    tg_status last;
    int have_last;
    /* Totals across process instances. */
    int64_t base_progress, base_dropped, base_overruns, base_gaps, base_artifacts, base_raises;
    uint32_t pending;
    /* Fault tracking for recovery times. */
    int64_t t_fault;
    char fault[24];
    int64_t t_detect;
    char cause[64];
    int recovering;
    int watchdog_kill;
    int64_t recent[5]; /* times of the last restarts, for crash-loop protection */
} child_t;

typedef struct {
    int64_t t;
    char kind[12];
    char text[192];
} event_t;

typedef struct {
    int64_t t;
    int role;
    char cause[64];
    double detect_ms;
    double recover_ms;
} recovery_t;

static struct {
    pthread_mutex_t mu;
    char id[32];
    int period_us;
    int deadline_us;
    int64_t t_start;
    int rt_wanted;
    int rt_permitted;
    int occlusion;
    int64_t t_occlusion;
    int alarm_latched;
    int ack_sent;
    double last_alarm_ms;
    int load_on;
    int nburn;
    pthread_t burners[MAX_BURNERS];
    _Atomic int burn;
    _Atomic int quit;
    child_t ch[TG_ROLE_COUNT];

    float wake_trace[TRACE_N];
    uint32_t wake_n;
    float e2e_trace[TRACE_N];
    uint32_t e2e_n;
    float press[PRESS_N];
    uint32_t press_n;
    event_t ev[EVENTS_N];
    uint32_t ev_n;
    recovery_t rec[RECOV_N];
    uint32_t rec_n;

    char web_path[PATH_MAX];
    tg_ring_handle ring;
} S = {.mu = PTHREAD_MUTEX_INITIALIZER};

/* ---------------------------------------------------------------- events */

static void event(const char *kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void event(const char *kind, const char *fmt, ...) {
    event_t *e = &S.ev[S.ev_n++ % EVENTS_N];
    e->t = tg_now_ns();
    snprintf(e->kind, sizeof e->kind, "%s", kind);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->text, sizeof e->text, fmt, ap);
    va_end(ap);
    tg_log("%s", e->text);
}

/* ---------------------------------------------------------------- children */

static void spawn_child(child_t *c) {
    char period[16], deadline[16];
    snprintf(period, sizeof period, "%d", S.period_us);
    snprintf(deadline, sizeof deadline, "%d", S.deadline_us);
    char *argv[12];
    int n = 0;
    argv[n++] = c->exe;
    argv[n++] = "--id";
    argv[n++] = S.id;
    argv[n++] = c == &S.ch[TG_ROLE_SENSOR] ? "--period-us" : "--deadline-us";
    argv[n++] = c == &S.ch[TG_ROLE_SENSOR] ? period : deadline;
    if (!S.rt_wanted) argv[n++] = "--no-rt";
    argv[n] = NULL;

    pid_t pid;
    int rc = posix_spawn(&pid, c->exe, NULL, NULL, argv, environ);
    c->t_spawn = tg_now_ns();
    c->watchdog_kill = 0;
    if (rc != 0) {
        c->state = CH_HELD;
        c->t_hold_until = c->t_spawn + TG_NS_PER_S;
        event("error", "Could not start %s: %s", c->name, strerror(rc));
        return;
    }
    c->pid = pid;
    c->state = CH_STARTING;
}

/* Called with the lock held, after a child process is gone. */
static void child_gone(child_t *c, const char *cause, int64_t now) {
    if (c->have_last) {
        /* Keep the totals of the old process. */
        c->base_progress += (int64_t)c->last.progress;
        c->base_dropped += (int64_t)c->last.dropped;
        c->base_overruns += (int64_t)c->last.overruns;
        c->base_gaps += (int64_t)c->last.gaps;
        c->base_artifacts += (int64_t)c->last.artifacts;
        c->base_raises += (int64_t)c->last.alarm_raises;
        c->have_last = 0;
    }
    if (!c->recovering) {
        c->recovering = 1;
        c->t_detect = now;
        snprintf(c->cause, sizeof c->cause, "%s", cause);
        if (now - c->t_fault > 2 * TG_NS_PER_S) c->t_fault = now; /* not injected: count from detection */
    }
    c->pid = 0;
    c->state = CH_DOWN;
    if (atomic_load(&S.quit)) return;

    /* Crash-loop protection: 5 restarts within 10 s means wait 2 s before the next one. */
    if (c->recent[0] && now - c->recent[0] < 10 * TG_NS_PER_S) {
        c->state = CH_HELD;
        c->t_hold_until = now + 2 * TG_NS_PER_S;
        event("warn", "%s restarted 5 times in 10 s. Waiting 2 s before the next start.", c->name);
    } else {
        spawn_child(c);
    }
    memmove(c->recent, c->recent + 1, sizeof c->recent - sizeof c->recent[0]);
    c->recent[4] = now;
    c->restarts++;
}

static const char *signal_text(int sig) {
    switch (sig) {
    case SIGABRT: return "crashed (SIGABRT)";
    case SIGSEGV: return "crashed (SIGSEGV)";
    case SIGKILL: return "was killed (SIGKILL)";
    case SIGTERM: return "was stopped (SIGTERM)";
    default: return "died from a signal";
    }
}

static void *reaper(void *arg) {
    (void)arg;
    for (;;) {
        int st;
        pid_t pid = waitpid(-1, &st, 0);
        if (pid < 0) {
            if (errno == ECHILD) tg_sleep_ms(20);
            continue;
        }
        int64_t now = tg_now_ns();
        pthread_mutex_lock(&S.mu);
        for (int r = 0; r < TG_ROLE_COUNT; r++) {
            child_t *c = &S.ch[r];
            if (c->pid != pid) continue;
            char cause[64];
            if (c->watchdog_kill)
                snprintf(cause, sizeof cause, "missed heartbeat");
            else if (WIFSIGNALED(st))
                snprintf(cause, sizeof cause, "%s", signal_text(WTERMSIG(st)));
            else
                snprintf(cause, sizeof cause, "exited with code %d", WEXITSTATUS(st));
            if (!atomic_load(&S.quit) && !c->watchdog_kill) event("fault", "%s %s. Restarting.", c->name, cause);
            child_gone(c, cause, now);
        }
        pthread_mutex_unlock(&S.mu);
    }
    return NULL;
}

static void *watchdog(void *arg) {
    (void)arg;
    for (;;) {
        tg_sleep_ms(10);
        int64_t now = tg_now_ns();
        pthread_mutex_lock(&S.mu);
        for (int r = 0; r < TG_ROLE_COUNT; r++) {
            child_t *c = &S.ch[r];
            if (c->state == CH_HELD && now >= c->t_hold_until) spawn_child(c);
            int late = 0;
            if (c->state == CH_RUNNING && now - c->t_status > WATCHDOG_MS * TG_NS_PER_MS) late = 1;
            if (c->state == CH_STARTING && now - c->t_spawn > START_TIMEOUT_MS * TG_NS_PER_MS) late = 1;
            if (late && !c->watchdog_kill && c->pid > 0) {
                c->watchdog_kill = 1;
                c->recovering = 1;
                c->t_detect = now;
                snprintf(c->cause, sizeof c->cause, "missed heartbeat");
                if (now - c->t_fault > 2 * TG_NS_PER_S) c->t_fault = now;
                event("fault", "%s missed its heartbeat for %d ms. Killing and restarting it.", c->name,
                      (int)((now - (c->state == CH_RUNNING ? c->t_status : c->t_spawn)) / TG_NS_PER_MS));
                kill(c->pid, SIGKILL);
            }
        }
        pthread_mutex_unlock(&S.mu);
    }
    return NULL;
}

/* ---------------------------------------------------------------- CPU load */

static void *burner(void *arg) {
    (void)arg;
    tg_rt_set(pthread_self(), 0); /* normal priority, like any ordinary application */
    static const size_t SIZE = 4u << 20;
    volatile unsigned char *mem = malloc(SIZE);
    volatile double x = 1.0;
    unsigned i = 0;
    while (atomic_load_explicit(&S.burn, memory_order_relaxed)) {
        for (int k = 0; k < 20000; k++)
            x = x * 1.0000001 + 0.5;
        if (mem) /* walk memory too, so caches are disturbed */
            for (size_t j = 0; j < SIZE; j += 64)
                mem[j] = (unsigned char)(i + j);
        i++;
    }
    free((void *)mem);
    return NULL;
}

static void set_load(int on) {
    if (on == S.load_on) return;
    if (on) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        S.nburn = (int)(cpus > 0 ? cpus * 2 : 4);
        if (S.nburn > MAX_BURNERS) S.nburn = MAX_BURNERS;
        atomic_store(&S.burn, 1);
        for (int i = 0; i < S.nburn; i++)
            pthread_create(&S.burners[i], NULL, burner, NULL);
        event("info", "CPU load on: %d busy threads at normal priority.", S.nburn);
    } else {
        atomic_store(&S.burn, 0);
        for (int i = 0; i < S.nburn; i++)
            pthread_join(S.burners[i], NULL);
        event("info", "CPU load off.");
    }
    S.load_on = on;
}

/* ---------------------------------------------------------------- status messages */

static void push_trace(float *buf, uint32_t *n, float v) { buf[(*n)++ % TRACE_N] = v; }

static void handle_status(const tg_status *st, tg_status_reply *rep) {
    int64_t now = tg_now_ns();
    memset(rep, 0, sizeof *rep);
    if (st->role >= TG_ROLE_COUNT) {
        rep->status = -EINVAL;
        return;
    }
    child_t *c = &S.ch[st->role];
    if (st->pid != c->pid) {
        /* Not the process we started (for example a leftover from an old run). Ignore it. */
        rep->status = -ESRCH; /* the child exits when it sees this */
        return;
    }

    if (st->hello) {
        c->state = CH_RUNNING;
        if (c->recovering) {
            c->recovering = 0;
            recovery_t *r = &S.rec[S.rec_n++ % RECOV_N];
            r->t = now;
            r->role = st->role;
            memcpy(r->cause, c->cause, sizeof r->cause);
            r->detect_ms = (double)(c->t_detect - c->t_fault) / 1e6;
            r->recover_ms = (double)(now - c->t_fault) / 1e6;
            event("recover", "%s is back after %.1f ms (%s, detected after %.1f ms).", c->name, r->recover_ms, c->cause,
                  r->detect_ms);
        }
    } else {
        c->last = *st;
        c->have_last = 1;
        if (st->role == TG_ROLE_SENSOR) {
            push_trace(S.wake_trace, &S.wake_n, (float)st->lat.window_max_us);
        } else {
            push_trace(S.e2e_trace, &S.e2e_n, (float)st->lat.window_max_us);
            for (uint32_t i = 0; i < st->n_pressure && i < TG_PRESSURE_PER_STATUS; i++)
                S.press[S.press_n++ % PRESS_N] = st->pressure[i];

            if (st->alarm_active && !S.alarm_latched) {
                S.alarm_latched = 1;
                S.ack_sent = 0;
            }
            if (st->alarm_latency_ms >= 0) {
                S.last_alarm_ms = st->alarm_latency_ms;
                event("alarm", "Occlusion alarm. Raised %.1f ms after the pressure crossed 300 mmHg.",
                      st->alarm_latency_ms);
            }
            /* The alarm only clears after an acknowledgement. A restart alone never clears it. */
            if (!st->alarm_active && S.alarm_latched && S.ack_sent) {
                S.alarm_latched = 0;
                event("info", "Alarm cleared.");
            }
        }
    }
    c->t_status = now;

    rep->cmds = c->pending;
    c->pending = 0;
    if (rep->cmds & (TG_CMD_CRASH | TG_CMD_HANG)) c->t_fault = now; /* delivered now */
    rep->rt_wanted = (uint8_t)S.rt_wanted;
    rep->occlusion = (uint8_t)S.occlusion;
    rep->restore_alarm = (uint8_t)(st->role == TG_ROLE_MONITOR && st->hello && S.alarm_latched);
}

/* ---------------------------------------------------------------- HTTP API */

static void json_lat(tg_buf *b, const tg_lat_summary *l) {
    tg_buf_printf(b, "{\"count\":%llu,\"over\":%llu,\"p50\":%u,\"p99\":%u,\"p999\":%u,\"max\":%u,\"coarse\":[",
                  (unsigned long long)l->count, (unsigned long long)l->over_limit, l->p50_us, l->p99_us, l->p999_us,
                  l->max_us);
    for (int i = 0; i < TG_COARSE_N; i++)
        tg_buf_printf(b, "%s%u", i ? "," : "", l->coarse[i]);
    tg_buf_printf(b, "]}");
}

static void json_ring(tg_buf *b, const float *buf, uint32_t n, uint32_t cap) {
    uint32_t count = n < cap ? n : cap;
    tg_buf_printf(b, "[");
    for (uint32_t i = 0; i < count; i++)
        tg_buf_printf(b, "%s%.1f", i ? "," : "", buf[(n - count + i) % cap]);
    tg_buf_printf(b, "]");
}

static void json_state(tg_buf *b) {
    int64_t now = tg_now_ns();
    tg_buf_printf(b, "{\"uptime_s\":%.1f,\"ipc\":", (double)(now - S.t_start) / 1e9);
    tg_buf_json_str(b, tg_ipc_backend());
    tg_buf_printf(b,
                  ",\"period_us\":%d,\"deadline_us\":%d,\"rt_wanted\":%d,\"rt_permitted\":%d,\"load\":%d,"
                  "\"occlusion\":%d,\"alarm\":{\"active\":%d,\"last_latency_ms\":%.1f,\"limit_mmhg\":300},",
                  S.period_us, S.deadline_us, S.rt_wanted, S.rt_permitted, S.load_on, S.occlusion, S.alarm_latched,
                  S.last_alarm_ms);
    for (int r = 0; r < TG_ROLE_COUNT; r++) {
        child_t *c = &S.ch[r];
        const tg_status *l = &c->last;
        int h = c->have_last;
        tg_buf_printf(b,
                      "\"%s\":{\"state\":\"%s\",\"pid\":%d,\"restarts\":%d,\"rt\":%d,\"heartbeat_age_ms\":%.0f,"
                      "\"progress\":%lld,\"dropped\":%lld,\"overruns\":%lld,\"gaps\":%lld,\"artifacts\":%lld,"
                      "\"alarm_raises\":%lld,\"alarm_active\":%d,\"pressure_now\":%.1f,\"lat\":",
                      r == TG_ROLE_SENSOR ? "sensor" : "monitor", state_name[c->state], (int)c->pid, c->restarts,
                      h ? l->rt_active : 0, c->t_status ? (double)(now - c->t_status) / 1e6 : -1.0,
                      (long long)(c->base_progress + (h ? (int64_t)l->progress : 0)),
                      (long long)(c->base_dropped + (h ? (int64_t)l->dropped : 0)),
                      (long long)(c->base_overruns + (h ? (int64_t)l->overruns : 0)),
                      (long long)(c->base_gaps + (h ? (int64_t)l->gaps : 0)),
                      (long long)(c->base_artifacts + (h ? (int64_t)l->artifacts : 0)),
                      (long long)(c->base_raises + (h ? (int64_t)l->alarm_raises : 0)), h ? l->alarm_active : 0,
                      h ? l->pressure_now : 0.0);
        tg_lat_summary empty;
        memset(&empty, 0, sizeof empty);
        json_lat(b, h ? &l->lat : &empty);
        tg_buf_printf(b, "},");
    }
    tg_buf_printf(b, "\"wake_trace\":");
    json_ring(b, S.wake_trace, S.wake_n, TRACE_N);
    tg_buf_printf(b, ",\"e2e_trace\":");
    json_ring(b, S.e2e_trace, S.e2e_n, TRACE_N);
    tg_buf_printf(b, ",\"pressure\":");
    json_ring(b, S.press, S.press_n, PRESS_N);

    tg_buf_printf(b, ",\"recoveries\":[");
    uint32_t rc = S.rec_n < RECOV_N ? S.rec_n : RECOV_N;
    for (uint32_t i = 0; i < rc; i++) {
        const recovery_t *r = &S.rec[(S.rec_n - rc + i) % RECOV_N];
        tg_buf_printf(b, "%s{\"t\":%.2f,\"process\":\"%s\",\"cause\":", i ? "," : "", (double)(r->t - S.t_start) / 1e9,
                      r->role == TG_ROLE_SENSOR ? "sensor" : "monitor");
        tg_buf_json_str(b, r->cause);
        tg_buf_printf(b, ",\"detect_ms\":%.1f,\"recover_ms\":%.1f}", r->detect_ms, r->recover_ms);
    }
    tg_buf_printf(b, "],\"events\":[");
    uint32_t ec = S.ev_n < EVENTS_N ? S.ev_n : EVENTS_N;
    for (uint32_t i = 0; i < ec; i++) {
        const event_t *e = &S.ev[(S.ev_n - ec + i) % EVENTS_N];
        tg_buf_printf(b, "%s{\"t\":%.2f,\"kind\":", i ? "," : "", (double)(e->t - S.t_start) / 1e9);
        tg_buf_json_str(b, e->kind);
        tg_buf_printf(b, ",\"text\":");
        tg_buf_json_str(b, e->text);
        tg_buf_printf(b, "}");
    }
    tg_buf_printf(b, "]}");
}

static int fault(const char *name) {
    child_t *sen = &S.ch[TG_ROLE_SENSOR], *mon = &S.ch[TG_ROLE_MONITOR];
    if (!strcmp(name, "sensor-crash")) {
        sen->pending |= TG_CMD_CRASH;
        snprintf(sen->fault, sizeof sen->fault, "crash");
        event("inject", "Injected: sensor crash.");
    } else if (!strcmp(name, "sensor-hang")) {
        sen->pending |= TG_CMD_HANG;
        event("inject", "Injected: sensor hang (deadlock).");
    } else if (!strcmp(name, "monitor-crash")) {
        mon->pending |= TG_CMD_CRASH;
        event("inject", "Injected: monitor crash.");
    } else if (!strcmp(name, "monitor-hang")) {
        mon->pending |= TG_CMD_HANG;
        event("inject", "Injected: monitor hang (deadlock).");
    } else if (!strcmp(name, "occlusion-on")) {
        if (!S.occlusion) event("inject", "Injected: occlusion. The line pressure starts to rise.");
        S.occlusion = 1;
        S.t_occlusion = tg_now_ns();
    } else if (!strcmp(name, "occlusion-off")) {
        if (S.occlusion) event("inject", "Occlusion removed. The pressure falls back.");
        S.occlusion = 0;
    } else if (!strcmp(name, "ack")) {
        mon->pending |= TG_CMD_ACK_ALARM;
        S.ack_sent = 1;
        if (S.alarm_latched) event("info", "Alarm acknowledged. It clears once the pressure is below 250 mmHg.");
    } else if (!strcmp(name, "load-on")) {
        set_load(1);
    } else if (!strcmp(name, "load-off")) {
        set_load(0);
    } else if (!strcmp(name, "rt-on") || !strcmp(name, "rt-off")) {
        S.rt_wanted = name[3] == 'o' && name[4] == 'n';
        event("info", "Real-time priority for the pipeline: %s.", S.rt_wanted ? "on" : "off");
    } else if (!strcmp(name, "reset")) {
        sen->pending |= TG_CMD_RESET_STATS;
        mon->pending |= TG_CMD_RESET_STATS;
        S.wake_n = S.e2e_n = 0;
        for (int r = 0; r < TG_ROLE_COUNT; r++) {
            child_t *c = &S.ch[r];
            c->base_overruns = c->have_last ? -(int64_t)c->last.overruns : 0;
            c->base_dropped = c->have_last ? -(int64_t)c->last.dropped : 0;
            c->base_gaps = c->have_last ? -(int64_t)c->last.gaps : 0;
        }
        event("info", "Statistics reset.");
    } else {
        return 0;
    }
    return 1;
}

static void serve_file(const char *path, tg_http_response *res) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        res->status = 404;
        tg_buf_printf(&res->body, "dashboard not found at %s (use --web)\n", path);
        return;
    }
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
        tg_buf_printf(&res->body, "%.*s", (int)n, chunk);
    fclose(f);
    res->status = 200;
    res->content_type = "text/html; charset=utf-8";
}

static void http_handler(const char *method, const char *path, tg_http_response *res, void *ctx) {
    (void)ctx;
    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        serve_file(S.web_path, res);
        return;
    }
    res->content_type = "application/json";
    if (!strcmp(method, "GET") && !strcmp(path, "/api/state")) {
        pthread_mutex_lock(&S.mu);
        json_state(&res->body);
        pthread_mutex_unlock(&S.mu);
        res->status = 200;
        return;
    }
    if (!strncmp(path, "/api/fault/", 11)) {
        if (strcmp(method, "POST") != 0) {
            res->status = 405;
            tg_buf_printf(&res->body, "{\"ok\":false,\"error\":\"use POST\"}");
            return;
        }
        pthread_mutex_lock(&S.mu);
        int ok = fault(path + 11);
        pthread_mutex_unlock(&S.mu);
        res->status = ok ? 200 : 404;
        tg_buf_printf(&res->body, "{\"ok\":%s}", ok ? "true" : "false");
        return;
    }
    tg_buf_printf(&res->body, "{\"ok\":false,\"error\":\"not found\"}");
}

static void *http_thread(void *arg) {
    tg_http_serve(*(int *)arg, http_handler, NULL);
    return NULL;
}

/* ---------------------------------------------------------------- main */

static void on_signal(int sig) {
    (void)sig;
    atomic_store(&S.quit, 1);
}

static void find_web(const char *dir, const char *opt) {
    if (opt) {
        snprintf(S.web_path, sizeof S.web_path, "%s", opt);
        return;
    }
    const char *tries[] = {"%s/../web/dashboard.html", "%s/web/dashboard.html", "%s/dashboard.html"};
    for (size_t i = 0; i < sizeof tries / sizeof tries[0]; i++) {
        snprintf(S.web_path, sizeof S.web_path, tries[i], dir);
        struct stat sb;
        if (stat(S.web_path, &sb) == 0) return;
    }
    snprintf(S.web_path, sizeof S.web_path, "web/dashboard.html");
}

int main(int argc, char **argv) {
    tg_log_init("supervisor");
    const char *id = tg_arg(argc, argv, "--id");
    const char *port = tg_arg(argc, argv, "--port");
    const char *listen_addr = tg_arg(argc, argv, "--listen");
    const char *period = tg_arg(argc, argv, "--period-us");
    snprintf(S.id, sizeof S.id, "%s", id ? id : "default");
    S.period_us = period ? atoi(period) : 1000;
    S.deadline_us = S.period_us;
    S.rt_wanted = !tg_flag(argc, argv, "--no-rt");
    S.t_start = tg_now_ns();
    S.last_alarm_ms = -1;

    char self[PATH_MAX];
    if (!realpath(argv[0], self)) snprintf(self, sizeof self, "%s", argv[0]);
    char *dir = dirname(self);
    snprintf(S.ch[TG_ROLE_SENSOR].exe, PATH_MAX, "%s/tg-sensor", dir);
    snprintf(S.ch[TG_ROLE_MONITOR].exe, PATH_MAX, "%s/tg-monitor", dir);
    S.ch[TG_ROLE_SENSOR].name = "Sensor";
    S.ch[TG_ROLE_MONITOR].name = "Monitor";
    find_web(dir, tg_arg(argc, argv, "--web"));

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int rc = tg_ring_create(S.id, &S.ring);
    if (rc) {
        tg_log("cannot create sample ring: %s", strerror(-rc));
        return 1;
    }
    S.ring.ring->period_us = (uint32_t)S.period_us;

    char name[64];
    tg_name_supervisor(S.id, name, sizeof name);
    tg_server *srv;
    rc = tg_server_open(name, &srv);
    if (rc) {
        tg_log("cannot open channel %s: %s", name, strerror(-rc));
        return 1;
    }

    int http_fd = tg_http_listen(listen_addr ? listen_addr : "127.0.0.1", port ? atoi(port) : 8080);
    if (http_fd < 0) {
        tg_log("cannot listen on port %s: %s", port ? port : "8080", strerror(-http_fd));
        return 1;
    }

    /* The supervisor runs above normal work but below the pipeline. */
    S.rt_permitted = tg_rt_set(pthread_self(), TG_PRIO_SUPERVISOR) == 0;
    tg_log("IPC: %s", tg_ipc_backend());
    tg_log("real-time priority %s", S.rt_permitted ? "available" : "NOT available (run as root or grant CAP_SYS_NICE)");
    tg_log("dashboard: http://%s:%s/", listen_addr ? listen_addr : "127.0.0.1", port ? port : "8080");

    pthread_t t;
    pthread_create(&t, NULL, reaper, NULL); /* threads inherit FIFO 40 from main */
    pthread_create(&t, NULL, watchdog, NULL);
    pthread_create(&t, NULL, http_thread, &http_fd);
    tg_rt_set(t, 0); /* the web server runs at normal priority */

    pthread_mutex_lock(&S.mu);
    event("info", "Started. Period %d us. IPC: %s.", S.period_us, tg_ipc_backend());
    spawn_child(&S.ch[TG_ROLE_SENSOR]);
    spawn_child(&S.ch[TG_ROLE_MONITOR]);
    pthread_mutex_unlock(&S.mu);

    while (!atomic_load(&S.quit)) {
        union {
            tg_hdr hdr;
            tg_status st;
            unsigned char raw[TG_IPC_MAX_MSG];
        } msg;
        tg_rcvid rid;
        int n = tg_server_receive(srv, &msg, sizeof msg, &rid, 100);
        if (n < 0) continue;
        tg_status_reply rep;
        memset(&rep, 0, sizeof rep);
        if (n == (int)sizeof(tg_status) && msg.hdr.type == TG_MSG_STATUS) {
            pthread_mutex_lock(&S.mu);
            handle_status(&msg.st, &rep);
            pthread_mutex_unlock(&S.mu);
        } else {
            rep.status = -EINVAL; /* never trust the channel: check type and size */
        }
        tg_server_reply(srv, &rid, &rep, sizeof rep);
    }

    tg_log("shutting down");
    pthread_mutex_lock(&S.mu);
    set_load(0);
    for (int r = 0; r < TG_ROLE_COUNT; r++)
        if (S.ch[r].pid > 0) kill(S.ch[r].pid, SIGTERM);
    pthread_mutex_unlock(&S.mu);
    tg_sleep_ms(300);
    pthread_mutex_lock(&S.mu);
    for (int r = 0; r < TG_ROLE_COUNT; r++)
        if (S.ch[r].pid > 0) kill(S.ch[r].pid, SIGKILL);
    pthread_mutex_unlock(&S.mu);
    tg_server_close(srv);
    tg_ring_close(&S.ring);
    tg_ring_unlink(&S.ring);
    return 0;
}
