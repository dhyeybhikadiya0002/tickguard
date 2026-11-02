/*
 * Send/Receive/Reply on POSIX systems, using Unix SOCK_SEQPACKET sockets.
 *
 * SEQPACKET keeps message boundaries, like QNX messages.
 * Each packet starts with a 32-bit tag. The server echoes it in the reply.
 * After a timeout, a late reply has an old tag, and the next tg_send() drops it.
 * QNX does not need this: the kernel cancels a timed-out send.
 */
#if !defined(__QNX__)

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "tg/ipc.h"
#include "tg/time.h"

#define MAX_CLIENTS 32

struct tg_server {
    int listen_fd;
    int clients[MAX_CLIENTS];
    int n;
    int next; /* round-robin start */
    char path[108];
};

static uint32_t g_tag;

static int sock_path(const char *name, char *out, size_t cap) {
    const char *dir = getenv("TG_RUN_DIR");
    if (!dir || !*dir) dir = "/tmp";
    int n = snprintf(out, cap, "%s/%s.sock", dir, name);
    return (n > 0 && (size_t)n < cap) ? 0 : -ENAMETOOLONG;
}

const char *tg_ipc_backend(void) { return "POSIX SOCK_SEQPACKET (QNX-style send/receive/reply)"; }

int tg_server_open(const char *name, tg_server **out) {
    tg_server *s = calloc(1, sizeof *s);
    if (!s) return -ENOMEM;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    int rc = sock_path(name, s->path, sizeof s->path);
    if (rc) {
        free(s);
        return rc;
    }
    memcpy(addr.sun_path, s->path, strlen(s->path) + 1);
    unlink(s->path);
    s->listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0 || bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        listen(s->listen_fd, 16) != 0) {
        int e = errno;
        if (s->listen_fd >= 0) close(s->listen_fd);
        free(s);
        return -e;
    }
    chmod(s->path, 0600);
    *out = s;
    return 0;
}

static void drop_client(tg_server *s, int i) {
    close(s->clients[i]);
    s->clients[i] = s->clients[--s->n];
}

int tg_server_receive(tg_server *s, void *buf, size_t cap, tg_rcvid *rcvid, int timeout_ms) {
    int64_t deadline = timeout_ms < 0 ? 0 : tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS;
    unsigned char pkt[4 + TG_IPC_MAX_MSG];
    for (;;) {
        struct pollfd fds[MAX_CLIENTS + 1];
        fds[0] = (struct pollfd){.fd = s->listen_fd, .events = POLLIN};
        for (int i = 0; i < s->n; i++)
            fds[i + 1] = (struct pollfd){.fd = s->clients[i], .events = POLLIN};

        int wait = -1;
        if (timeout_ms >= 0) {
            int64_t left = deadline - tg_now_ns();
            if (left <= 0) return -ETIMEDOUT;
            wait = (int)((left + TG_NS_PER_MS - 1) / TG_NS_PER_MS);
        }
        int polled = s->n;
        int r = poll(fds, (nfds_t)polled + 1, wait);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (r == 0) return -ETIMEDOUT;

        /* Scan the polled clients round-robin, so one busy client cannot starve the others. */
        for (int k = 0; k < polled; k++) {
            int i = (s->next + k) % polled;
            if (!(fds[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = recv(s->clients[i], pkt, sizeof pkt, 0);
            if (n <= 0) {
                drop_client(s, i); /* client exited: the QNX disconnect pulse */
                goto again;        /* indexes changed; poll again */
            }
            if (n < 4) continue;
            size_t len = (size_t)n - 4;
            if (len > cap) len = cap;
            memcpy(&rcvid->tag, pkt, 4);
            rcvid->id = s->clients[i];
            memcpy(buf, pkt + 4, len);
            s->next = i + 1;
            return (int)len;
        }

        if (fds[0].revents & POLLIN) {
            int c = accept(s->listen_fd, NULL, NULL);
            if (c >= 0) {
                if (s->n < MAX_CLIENTS)
                    s->clients[s->n++] = c;
                else
                    close(c);
            }
        }
    again:;
    }
}

int tg_server_reply(tg_server *s, const tg_rcvid *rcvid, const void *buf, size_t len) {
    (void)s;
    unsigned char pkt[4 + TG_IPC_MAX_MSG];
    if (len > TG_IPC_MAX_MSG) return -EMSGSIZE;
    memcpy(pkt, &rcvid->tag, 4);
    memcpy(pkt + 4, buf, len);
    if (send((int)rcvid->id, pkt, len + 4, MSG_NOSIGNAL | MSG_DONTWAIT) < 0) return -errno;
    return 0;
}

void tg_server_close(tg_server *s) {
    if (!s) return;
    for (int i = 0; i < s->n; i++)
        close(s->clients[i]);
    close(s->listen_fd);
    unlink(s->path);
    free(s);
}

int tg_connect(const char *name, int timeout_ms) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    char path[108];
    int rc = sock_path(name, path, sizeof path);
    if (rc) return rc;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    int64_t deadline = tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS;
    for (;;) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (fd < 0) return -errno;
        if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0) return fd;
        int e = errno;
        close(fd);
        if (tg_now_ns() >= deadline) return -e;
        tg_sleep_ms(10);
    }
}

int tg_send(int conn, const void *msg, size_t len, void *reply, size_t cap, int timeout_ms) {
    unsigned char pkt[4 + TG_IPC_MAX_MSG];
    if (len > TG_IPC_MAX_MSG) return -EMSGSIZE;
    uint32_t tag = ++g_tag;
    memcpy(pkt, &tag, 4);
    memcpy(pkt + 4, msg, len);
    /* Never block on send: a full socket means the server is not reading. */
    if (send(conn, pkt, len + 4, MSG_NOSIGNAL | MSG_DONTWAIT) < 0) {
        int e = errno;
        return e == EAGAIN || e == EWOULDBLOCK ? -ETIMEDOUT : -e;
    }
    int64_t deadline = tg_now_ns() + (int64_t)timeout_ms * TG_NS_PER_MS;
    for (;;) {
        int64_t left = deadline - tg_now_ns();
        if (left <= 0) return -ETIMEDOUT;
        struct pollfd p = {.fd = conn, .events = POLLIN};
        int r = poll(&p, 1, (int)((left + TG_NS_PER_MS - 1) / TG_NS_PER_MS));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (r == 0) return -ETIMEDOUT;
        ssize_t n = recv(conn, pkt, sizeof pkt, 0);
        if (n == 0) return -EPIPE;
        if (n < 0) return errno == EAGAIN ? -ETIMEDOUT : -errno;
        uint32_t got;
        if (n < 4) continue;
        memcpy(&got, pkt, 4);
        if (got != tag) continue; /* late reply to an earlier, timed-out send */
        size_t rl = (size_t)n - 4;
        if (rl > cap) rl = cap;
        memcpy(reply, pkt + 4, rl);
        return (int)rl;
    }
}

void tg_disconnect(int conn) {
    if (conn >= 0) close(conn);
}

#else
typedef int tg_empty_translation_unit; /* keeps -Wpedantic quiet on other platforms */
#endif
