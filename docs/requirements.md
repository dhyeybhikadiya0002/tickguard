# Tickguard requirements

Each requirement has an ID, a measurable limit, and a test.
`tests/system_test.py` runs every test and writes `docs/verification-report.md`.

Scenario: a pressure sensor on the line of an infusion pump.
If the line is blocked (an occlusion), the pressure rises.
The device must raise an alarm quickly, and it must keep working when software fails.

| ID | Requirement | Limit | Test |
| --- | --- | --- | --- |
| REQ-01 | The sensor samples at a fixed period. | 1000 µs period. Sample count within 0.1% of expected. No overruns. | `baseline` |
| REQ-02 | The sensor wakes up on time. | 99.9% of wake-ups within 200 µs of the scheduled time. | `baseline` |
| REQ-03 | Each sample is processed before its deadline. | At most 0.01% of samples take more than 1000 µs from scheduled time to processed. | `baseline` |
| REQ-04 | REQ-03 still holds when all CPU cores are busy with normal-priority work. | Same limit as REQ-03. | `cpu_load` |
| REQ-05 | An occlusion raises an alarm quickly. | Alarm within 100 ms of the true pressure crossing 300 mmHg, in every trial. | `occlusion_alarm` |
| REQ-06 | Short spikes do not raise an alarm. | Zero alarms in 20 s of normal pressure with random spikes. | `no_false_alarm` |
| REQ-07 | A crashed process is replaced quickly. | New process running within 200 ms of the crash. | `crash_recovery` |
| REQ-08 | A hung process is detected and replaced. | Detected within 400 ms. New process running within 600 ms. | `hang_recovery` |
| REQ-09 | A hung consumer does not slow the sensor. | While the monitor hangs, sensor wake-ups still meet REQ-02. Lost samples are counted, not blocked on. | `producer_protection` |
| REQ-10 | An active alarm survives a monitor restart. | Alarm is still active after the monitor is killed and restarted. | `alarm_survives_restart` |
| REQ-11 | A process that keeps crashing does not restart in a tight loop. | After 5 restarts within 10 s, the next restart waits 2 s. | `crash_loop_backoff` |

## Notes

- Limits are for a 1 kHz loop on a normal multi-core PC or a Raspberry Pi 4.
- REQ-02 to REQ-04 assume the pipeline runs with real-time (FIFO) priority.
  The dashboard can turn this off, to show why it matters.
- REQ-04 does not apply with real-time priority off. The test measures that case too, for comparison only.
