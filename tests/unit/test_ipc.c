#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "tg/ipc.h"
#include "tg/time.h"

static char name[64];

typedef struct {
    int delay_ms; /* reply after this long */
    int count;    /* messages to handle, then close */
} server_cfg;

static void *server(void *arg) {
    server_cfg *cfg = arg;
    tg_server *s;
    if (tg_server_open(name, &s) != 0) return NULL;
    for (int i = 0; i < cfg->count; i++) {
        char buf[TG_IPC_MAX_MSG];
        tg_rcvid id;
        int n = tg_server_receive(s, buf, sizeof buf, &id, 2000);
        if (n < 0) break;
        if (cfg->delay_ms) tg_sleep_ms(cfg->delay_ms);
        for (int k = 0; k < n; k++)
            buf[k] = (char)(buf[k] + 1); /* reply = message + 1 */
        tg_server_reply(s, &id, buf, (size_t)n);
    }
    tg_server_close(s);
    return NULL;
}

static void round_trip(void) {
    server_cfg cfg = {0, 3};
    pthread_t t;
    pthread_create(&t, NULL, server, &cfg);
    int c = tg_connect(name, 1000);
    CHECK(c >= 0);
    for (int i = 0; i < 3; i++) {
        char msg[4] = {1, 2, 3, (char)i}, rep[4] = {0};
        CHECK_EQ(tg_send(c, msg, 4, rep, 4, 500), 4);
        CHECK_EQ(rep[0], 2);
        CHECK_EQ(rep[3], i + 1);
    }
    tg_disconnect(c);
    pthread_join(t, NULL);
}

static void send_times_out_and_late_reply_is_ignored(void) {
    server_cfg cfg = {80, 2}; /* each reply takes 80 ms */
    pthread_t t;
    pthread_create(&t, NULL, server, &cfg);
    int c = tg_connect(name, 1000);
    char a = 10, b = 20, rep = 0;
    int64_t t0 = tg_now_ns();
    CHECK_EQ(tg_send(c, &a, 1, &rep, 1, 20), -ETIMEDOUT);
    CHECK((tg_now_ns() - t0) / TG_NS_PER_MS < 60);
    /* The late reply to the first send (11) must not be taken as the reply to this one (21). */
    CHECK_EQ(tg_send(c, &b, 1, &rep, 1, 500), 1);
    CHECK_EQ(rep, 21);
    tg_disconnect(c);
    pthread_join(t, NULL);
}

static void dead_server_gives_epipe(void) {
    server_cfg cfg = {0, 1};
    pthread_t t;
    pthread_create(&t, NULL, server, &cfg);
    int c = tg_connect(name, 1000);
    char m = 1, rep;
    CHECK_EQ(tg_send(c, &m, 1, &rep, 1, 500), 1);
    pthread_join(t, NULL); /* server handled one message and closed */
    int r = tg_send(c, &m, 1, &rep, 1, 200);
    CHECK(r == -EPIPE || r == -ECONNRESET || r == -ENOTCONN);
    tg_disconnect(c);
}

static void connect_waits_for_server(void) {
    CHECK(tg_connect(name, 50) < 0); /* no server yet */
    server_cfg cfg = {0, 1};
    pthread_t t;
    pthread_create(&t, NULL, server, &cfg);
    int c = tg_connect(name, 1000);
    CHECK(c >= 0);
    char m = 5, rep;
    CHECK_EQ(tg_send(c, &m, 1, &rep, 1, 500), 1);
    tg_disconnect(c);
    pthread_join(t, NULL);
}

static void receive_times_out(void) {
    tg_server *s;
    CHECK_EQ(tg_server_open(name, &s), 0);
    char buf[16];
    tg_rcvid id;
    int64_t t0 = tg_now_ns();
    CHECK_EQ(tg_server_receive(s, buf, sizeof buf, &id, 30), -ETIMEDOUT);
    int64_t ms = (tg_now_ns() - t0) / TG_NS_PER_MS;
    CHECK(ms >= 29 && ms < 200);
    tg_server_close(s);
}

int main(void) {
    snprintf(name, sizeof name, "tg-unit-%d", (int)getpid());
    RUN(round_trip);
    RUN(send_times_out_and_late_reply_is_ignored);
    RUN(dead_server_gives_epipe);
    RUN(connect_waits_for_server);
    RUN(receive_times_out);
    DONE("ipc");
}
