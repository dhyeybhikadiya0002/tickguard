/*
 * Send/Receive/Reply on QNX Neutrino, using the native kernel calls.
 *
 * Server: name_attach() registers a name and creates a channel.
 * Client: name_open() finds the name and returns a connection id.
 * Timeouts use TimerTimeout(), which arms a kernel timeout for the next blocking call.
 */
#if defined(__QNX__)

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <time.h>

#include "tg/ipc.h"
#include "tg/time.h"

struct tg_server {
    name_attach_t *att;
};

const char *tg_ipc_backend(void) { return "QNX native message passing (MsgSend/MsgReceive/MsgReply)"; }

int tg_server_open(const char *name, tg_server **out) {
    tg_server *s = calloc(1, sizeof *s);
    if (!s) return -ENOMEM;
    s->att = name_attach(NULL, name, 0);
    if (!s->att) {
        int e = errno;
        free(s);
        return -e;
    }
    *out = s;
    return 0;
}

static void arm_timeout(int flags, int timeout_ms) {
    if (timeout_ms < 0) return;
    uint64_t ns = (uint64_t)timeout_ms * (uint64_t)TG_NS_PER_MS;
    TimerTimeout(CLOCK_MONOTONIC, flags, NULL, &ns, NULL);
}

int tg_server_receive(tg_server *s, void *buf, size_t cap, tg_rcvid *rcvid, int timeout_ms) {
    /* Big enough for a pulse, which MsgReceive() needs, and for our largest message. */
    union {
        struct _pulse pulse;
        uint16_t type;
        unsigned char raw[TG_IPC_MAX_MSG];
    } msg;
    int64_t deadline = timeout_ms < 0 ? 0 : tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS;

    for (;;) {
        int left_ms = -1;
        if (timeout_ms >= 0) {
            int64_t left = deadline - tg_now_ns();
            if (left <= 0) return -ETIMEDOUT;
            left_ms = (int)((left + TG_NS_PER_MS - 1) / TG_NS_PER_MS);
        }
        arm_timeout(_NTO_TIMEOUT_RECEIVE, left_ms);

        struct _msg_info info;
        rcvid_t id = MsgReceive(s->att->chid, &msg, sizeof msg, &info);
        if (id == -1) {
            if (errno == EINTR) continue;
            return errno == ETIMEDOUT ? -ETIMEDOUT : -errno;
        }

        if (id == 0) {
            /* A pulse. Handle the system ones and keep waiting. */
            switch (msg.pulse.code) {
            case _PULSE_CODE_DISCONNECT:
                ConnectDetach(msg.pulse.scoid); /* a client closed its connection or exited */
                break;
            case _PULSE_CODE_UNBLOCK:
                /* A client timed out while waiting for our reply. Release it.
                   Since QNX 7.1 the rcvid is 64-bit and arrives in sival_long. */
                MsgError((rcvid_t)msg.pulse.value.sival_long, ETIMEDOUT);
                break;
            default: break;
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) {
            MsgReply(id, EOK, NULL, 0); /* name_open() from a new client */
            continue;
        }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {
            MsgError(id, ENOSYS); /* some other I/O message: not ours */
            continue;
        }

        size_t len = info.msglen;
        if (len > cap) len = cap;
        memcpy(buf, &msg, len);
        rcvid->id = (long)id;
        rcvid->tag = 0;
        return (int)len;
    }
}

int tg_server_reply(tg_server *s, const tg_rcvid *rcvid, const void *buf, size_t len) {
    (void)s;
    if (MsgReply((rcvid_t)rcvid->id, EOK, buf, len) == -1) return -errno;
    return 0;
}

void tg_server_close(tg_server *s) {
    if (!s) return;
    name_detach(s->att, 0);
    free(s);
}

int tg_connect(const char *name, int timeout_ms) {
    int64_t deadline = tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS;
    for (;;) {
        int coid = name_open(name, 0);
        if (coid != -1) return coid;
        int e = errno;
        if (tg_now_ns() >= deadline) return -e;
        tg_sleep_ms(10);
    }
}

int tg_send(int conn, const void *msg, size_t len, void *reply, size_t cap, int timeout_ms) {
    /* The timeout covers both waiting for the server to receive and to reply. */
    arm_timeout(_NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, timeout_ms);
    long rc = MsgSend(conn, msg, len, reply, cap);
    if (rc == -1) {
        int e = errno;
        /* A server that exited gives ESRCH or EBADF. Report it like a closed socket. */
        if (e == ESRCH) return -EPIPE;
        return -e;
    }
    return (int)cap;
}

void tg_disconnect(int conn) {
    if (conn >= 0) name_close(conn);
}

#else
typedef int tg_empty_translation_unit; /* keeps -Wpedantic quiet on other platforms */
#endif
