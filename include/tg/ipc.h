/*
 * Synchronous message passing, in the QNX style: Send, Receive, Reply.
 *
 * A client sends a message and blocks until the server replies.
 * Two back ends implement this API:
 *   ipc_qnx.c    native QNX Neutrino: name_attach, MsgReceive, MsgReply, MsgSend
 *   ipc_posix.c  Linux and other POSIX systems: Unix SOCK_SEQPACKET sockets
 *
 * Used for the control plane: status, heartbeats and commands.
 * Samples do not use it. See ring.h for why.
 *
 * All functions return a negative errno value on failure.
 */
#ifndef TG_IPC_H
#define TG_IPC_H

#include <stddef.h>
#include <stdint.h>

#define TG_IPC_MAX_MSG 1024

typedef struct tg_server tg_server;

typedef struct {
    long id;      /* QNX: rcvid. POSIX: client socket. */
    uint32_t tag; /* POSIX: matches a reply to its request. */
} tg_rcvid;

/* Server side. */
int tg_server_open(const char *name, tg_server **out);
/*
 * Waits for one message. timeout_ms < 0 waits forever.
 * Returns the message length, or -ETIMEDOUT.
 * Pulses and system messages are handled inside and never returned.
 */
int tg_server_receive(tg_server *s, void *buf, size_t cap, tg_rcvid *rcvid, int timeout_ms);
int tg_server_reply(tg_server *s, const tg_rcvid *rcvid, const void *buf, size_t len);
void tg_server_close(tg_server *s);

/* Client side. A connection is a small integer. */
int tg_connect(const char *name, int timeout_ms);
/*
 * Sends a message and waits for the reply. timeout_ms covers the whole call.
 * Returns the reply length, -ETIMEDOUT, or another negative errno.
 * After -EPIPE or -EBADF the server is gone: disconnect and connect again.
 */
int tg_send(int conn, const void *msg, size_t len, void *reply, size_t cap, int timeout_ms);
void tg_disconnect(int conn);

/* Name of the back end, for logs and the dashboard. */
const char *tg_ipc_backend(void);

#endif
