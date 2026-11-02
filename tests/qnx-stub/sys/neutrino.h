/* Stub for compile checks only. Signatures from the QNX 8.0 library reference. */
#ifndef STUB_NEUTRINO_H
#define STUB_NEUTRINO_H
#include <signal.h>
#include <sys/types.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifndef EOK
#define EOK 0
#endif

typedef long rcvid_t;

union stub_sigval {
    int sival_int;
    void *sival_ptr;
    long sival_long;
    unsigned long sival_ulong;
};

struct _pulse {
    uint16_t type;
    uint16_t subtype;
    int8_t code;
    uint8_t zero[3];
    union stub_sigval value;
    int32_t scoid;
};

struct _msg_info {
    uint32_t nd;
    uint32_t srcnd;
    pid_t pid;
    int32_t tid;
    int32_t chid;
    int32_t scoid;
    int32_t coid;
    int16_t priority;
    int16_t flags;
    size_t msglen;
    size_t srcmsglen;
    size_t dstmsglen;
};

#define _PULSE_CODE_UNBLOCK (-32)
#define _PULSE_CODE_DISCONNECT (-33)

#define _NTO_TIMEOUT_RECEIVE (1 << 2)
#define _NTO_TIMEOUT_SEND (1 << 3)
#define _NTO_TIMEOUT_REPLY (1 << 4)

rcvid_t MsgReceive(int chid, void *msg, size_t bytes, struct _msg_info *info);
int MsgReply(rcvid_t rcvid, long status, const void *msg, size_t bytes);
int MsgError(rcvid_t rcvid, int error);
long MsgSend(int coid, const void *smsg, size_t sbytes, void *rmsg, size_t rbytes);
int ConnectDetach(int coid);
int TimerTimeout(clockid_t id, int flags, const struct sigevent *notify, const uint64_t *ntime, uint64_t *otime);
#endif
