/*
 * Messages between the supervisor and its two children.
 *
 * Each child sends a STATUS message every 100 ms. It doubles as the heartbeat.
 * The supervisor's reply carries the commands and settings for that child.
 * So the supervisor never has to connect to a child.
 */
#ifndef TG_PROTO_H
#define TG_PROTO_H

#include <stdint.h>

#include "tg/stats.h"

/*
 * Message types start above the QNX I/O range (_IO_BASE 0x100 to _IO_MAX 0x1FF),
 * so a stray system message is never mistaken for ours.
 */
#define TG_MSG_STATUS 0x0301u

#define TG_STATUS_PERIOD_MS 100
#define TG_PRESSURE_PER_STATUS 16 /* decimated values, 100 Hz */

enum tg_role { TG_ROLE_SENSOR = 0, TG_ROLE_MONITOR = 1, TG_ROLE_COUNT = 2 };

/* First 4 bytes match struct _pulse (type, subtype), as QNX servers expect. */
typedef struct {
    uint16_t type;
    uint16_t subtype;
} tg_hdr;

typedef struct {
    tg_hdr hdr;
    uint8_t role;
    uint8_t hello; /* first status from a new process */
    uint8_t rt_active;
    uint8_t alarm_active;
    int32_t pid;
    uint64_t progress;  /* samples taken (sensor) or processed (monitor) */
    uint64_t dropped;   /* sensor: ring full. monitor: stale samples skipped at start */
    uint64_t overruns;  /* sensor: periods skipped because it woke too late */
    uint64_t gaps;      /* monitor: samples missing in the sequence */
    uint64_t artifacts; /* sensor: spikes added by the simulator */
    uint64_t alarm_raises;
    float alarm_latency_ms; /* latest raise, < 0 if unknown */
    float pressure_now;
    uint32_t n_pressure;
    float pressure[TG_PRESSURE_PER_STATUS];
    tg_lat_summary lat; /* sensor: wake-up latency. monitor: end-to-end latency */
} tg_status;

/* One-shot commands. Cleared after delivery. */
enum {
    TG_CMD_CRASH = 1u << 0,
    TG_CMD_HANG = 1u << 1,
    TG_CMD_RESET_STATS = 1u << 2,
    TG_CMD_ACK_ALARM = 1u << 3,
};

typedef struct {
    int32_t status;
    uint32_t cmds;
    /* Settings. Sent every time, so a restarted child picks them up at once. */
    uint8_t rt_wanted;
    uint8_t occlusion;     /* sensor: simulate a blocked line */
    uint8_t restore_alarm; /* monitor: an alarm was active before this process started */
    uint8_t pad;
} tg_status_reply;

/* Names of shared objects, derived from a run id so tests can run side by side. */
void tg_name_supervisor(const char *id, char *out, unsigned cap);

#endif
