#!/usr/bin/env python3
"""
End-to-end tests for Tickguard. Each test checks one or more requirements in docs/requirements.md.

It starts the supervisor, drives it through the HTTP API, and measures the results.
At the end it writes docs/verification-report.md: one row per requirement, with the measured value.

    sudo python3 tests/system_test.py            # full run, about 3 minutes
    sudo python3 tests/system_test.py --quick    # shorter runs, for a fast check

Run as root (or with CAP_SYS_NICE) so the pipeline gets real-time priority.
Timing results are only meaningful on real hardware. In a virtual machine the hypervisor
adds millisecond pauses, so timing rows are marked "not valid here" instead of PASS or FAIL.
"""
import argparse
import datetime
import json
import os
import platform
import subprocess
import sys
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

PASS, FAIL, NA = "PASS", "FAIL", "NOT VALID HERE"


class Tickguard:
    def __init__(self, build, port, extra=()):
        self.base = f"http://127.0.0.1:{port}"
        run_id = f"st{os.getpid()}"
        self.log = open(os.path.join(build, "system-test.log"), "w")
        self.proc = subprocess.Popen(
            [os.path.join(build, "tg-supervisor"), "--id", run_id, "--port", str(port), *extra],
            stdout=self.log, stderr=subprocess.STDOUT)
        self.wait(lambda s: s["sensor"]["state"] == "running" and s["monitor"]["state"] == "running", 5, "start")
        time.sleep(1.0)

    def state(self):
        with urllib.request.urlopen(self.base + "/api/state", timeout=2) as r:
            return json.load(r)

    def fault(self, name):
        req = urllib.request.Request(self.base + "/api/fault/" + name, method="POST", data=b"")
        with urllib.request.urlopen(req, timeout=2) as r:
            if not json.load(r)["ok"]:
                raise RuntimeError("fault rejected: " + name)

    def wait(self, pred, timeout, what):
        end = time.time() + timeout
        last = None
        while time.time() < end:
            try:
                last = self.state()
                if pred(last):
                    return last
            except OSError:
                pass
            time.sleep(0.02)
        raise TimeoutError(f"timed out waiting for {what}")

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.log.close()


def detect_vm():
    """Returns a short description if this is a virtual machine, else None. Containers alone are fine."""
    try:
        out = subprocess.run(["systemd-detect-virt", "--vm"], capture_output=True, text=True, timeout=2).stdout.strip()
        if out and out != "none":
            return out
    except (OSError, subprocess.SubprocessError):
        pass
    try:
        with open("/proc/cpuinfo") as f:
            if " hypervisor" in f.read():
                return "hypervisor CPU flag"
    except OSError:
        pass
    return None


def cpu_name():
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.startswith(("model name", "Model")):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or platform.machine()


class Report:
    def __init__(self, timing_valid, why_not):
        self.rows = []
        self.details = []
        self.timing_valid = timing_valid
        self.why_not = why_not

    def check(self, req, test, limit, measured, ok, timing=False):
        result = PASS if ok else FAIL
        if timing and not self.timing_valid:
            result = NA
        self.rows.append((req, test, limit, measured, result))
        mark = {"PASS": "ok  ", "FAIL": "FAIL", NA: "n/a "}[result]
        print(f"  {mark} {req} {test}: {measured} (limit {limit})")

    def note(self, title, lines):
        self.details.append((title, lines))


OVER_US = 5001  # percentile above the histogram range (5 ms)


def lat(s, who):
    return s[who]["lat"]


def p(v):
    return "> 5000 µs" if v == OVER_US else f"{v} µs"


def run_window(tg, seconds):
    """Resets the stats, waits, and returns the state plus the measured sample rate."""
    tg.fault("reset")
    time.sleep(0.3)  # let both processes apply the reset
    a = tg.state()
    t0 = time.time()
    time.sleep(seconds)
    b = tg.state()
    elapsed = time.time() - t0
    return a, b, elapsed


def test_baseline(tg, rep, secs, period_us):
    print("baseline: no load, real-time priority")
    a, b, el = run_window(tg, secs)
    samples = b["sensor"]["progress"] - a["sensor"]["progress"]
    expected = el * 1e6 / period_us
    err = abs(samples - expected) / expected
    overruns = b["sensor"]["overruns"] - a["sensor"]["overruns"]
    w, e = lat(b, "sensor"), lat(b, "monitor")
    miss = e["over"] / max(1, e["count"])
    rep.check("REQ-01", "baseline", "within 0.1%, 0 overruns",
              f"{samples} samples in {el:.2f} s ({err * 100:.3f}% off), {overruns} overruns",
              err <= 0.001 and overruns == 0, timing=True)
    rep.check("REQ-02", "baseline", "p99.9 ≤ 200 µs", f"p99.9 {p(w['p999'])}, max {w['max']} µs",
              w["p999"] <= 200, timing=True)
    rep.check("REQ-03", "baseline", "≤ 0.01% over 1 ms", f"{e['over']} of {e['count']} ({miss * 100:.3f}%)",
              miss <= 0.0001, timing=True)
    return ("No load, real-time on", w, e)


def test_cpu_load(tg, rep, secs):
    print("cpu_load: all cores busy, real-time on, then off")
    tg.fault("load-on")
    time.sleep(1)
    _, b, _ = run_window(tg, secs)
    w, e = lat(b, "sensor"), lat(b, "monitor")
    miss = e["over"] / max(1, e["count"])
    rep.check("REQ-04", "cpu_load", "≤ 0.01% over 1 ms", f"{e['over']} of {e['count']} ({miss * 100:.3f}%)",
              miss <= 0.0001, timing=True)
    on = ("CPU load, real-time on", w, e)

    tg.fault("rt-off")
    time.sleep(1)
    _, b, _ = run_window(tg, secs)
    off = ("CPU load, real-time OFF", lat(b, "sensor"), lat(b, "monitor"))
    tg.fault("rt-on")
    tg.fault("load-off")
    time.sleep(1)
    return [on, off]


def wait_clear(tg):
    """Removes the occlusion, waits for the pressure to fall, and acknowledges the alarm."""
    tg.fault("occlusion-off")
    tg.wait(lambda s: s["monitor"]["pressure_now"] < 200, 10, "pressure to fall")
    tg.fault("ack")
    tg.wait(lambda s: not s["alarm"]["active"], 5, "alarm to clear")


def test_occlusion_alarm(tg, rep, trials):
    print("occlusion_alarm")
    lats = []
    for _ in range(trials):
        raises = tg.state()["monitor"]["alarm_raises"]
        tg.fault("occlusion-on")
        s = tg.wait(lambda st: st["monitor"]["alarm_raises"] > raises and st["alarm"]["last_latency_ms"] >= 0,
                    5, "alarm")
        lats.append(s["alarm"]["last_latency_ms"])
        wait_clear(tg)
    worst = max(lats)
    rep.check("REQ-05", "occlusion_alarm", "≤ 100 ms, every trial",
              f"{trials} trials: " + ", ".join(f"{x:.1f}" for x in lats) + f" ms (worst {worst:.1f})",
              all(0 <= x <= 100 for x in lats))


def test_no_false_alarm(tg, rep, secs):
    print("no_false_alarm")
    a = tg.state()
    time.sleep(secs)
    b = tg.state()
    raises = b["monitor"]["alarm_raises"] - a["monitor"]["alarm_raises"]
    spikes = b["sensor"]["artifacts"] - a["sensor"]["artifacts"]
    rep.check("REQ-06", "no_false_alarm", "0 alarms", f"{raises} alarms in {secs} s, {spikes} spikes injected",
              raises == 0 and spikes > 0)


# The supervisor treats 5 restarts within 10 s as a crash loop and waits 2 s (REQ-11).
# Recovery trials are spaced so they never trigger that on purpose.
TRIAL_GAP_S = 2.7


def recover(tg, fault, who, gap=TRIAL_GAP_S):
    n = len(tg.state()["recoveries"])
    tg.fault(fault)
    s = tg.wait(lambda st: len(st["recoveries"]) > n and st["recoveries"][-1]["process"] == who, 5, "recovery")
    time.sleep(gap)
    return s["recoveries"][-1]


def test_crash_recovery(tg, rep, trials):
    print("crash_recovery")
    for who in ("sensor", "monitor"):
        back = [recover(tg, f"{who}-crash", who)["recover_ms"] for _ in range(trials)]
        rep.check("REQ-07", f"crash_recovery ({who})", "≤ 200 ms",
                  ", ".join(f"{x:.1f}" for x in back) + " ms", max(back) <= 200)


def test_hang_recovery(tg, rep, trials):
    print("hang_recovery")
    for who in ("sensor", "monitor"):
        rs = [recover(tg, f"{who}-hang", who) for _ in range(trials)]
        det = [r["detect_ms"] for r in rs]
        back = [r["recover_ms"] for r in rs]
        rep.check("REQ-08", f"hang_recovery ({who})", "detect ≤ 400 ms, back ≤ 600 ms",
                  f"detect {max(det):.1f} ms, back {max(back):.1f} ms (worst of {trials})",
                  max(det) <= 400 and max(back) <= 600)


def test_producer_protection(tg, rep, period_us):
    print("producer_protection")
    tg.fault("reset")
    time.sleep(0.5)
    a = tg.state()
    t0 = time.time()
    recover(tg, "monitor-hang", "monitor")
    time.sleep(1.0)
    b = tg.state()
    elapsed = time.time() - t0
    w = lat(b, "sensor")
    # If the sensor had blocked on the hung monitor, it would have lost about 300 ms of samples.
    # Each snapshot is as old as the sensor's last heartbeat, so correct the window by that age.
    samples = b["sensor"]["progress"] - a["sensor"]["progress"]
    elapsed += (a["sensor"]["heartbeat_age_ms"] - b["sensor"]["heartbeat_age_ms"]) / 1000
    expected = elapsed * 1e6 / period_us
    kept = samples / expected
    skipped = b["monitor"]["dropped"]
    rep.check("REQ-09", "producer_protection", "sensor keeps sampling; lost samples counted",
              f"sensor kept {kept * 100:.1f}% of its rate during a 300 ms hang; "
              f"new monitor counted {skipped} stale samples",
              kept >= 0.97 and skipped > 0)
    rep.check("REQ-09", "producer_protection (timing)", "sensor p99.9 ≤ 200 µs during the hang",
              f"p99.9 {p(w['p999'])}, max {w['max']} µs", w["p999"] <= 200, timing=True)


def test_alarm_survives_restart(tg, rep):
    print("alarm_survives_restart")
    tg.fault("occlusion-on")
    tg.wait(lambda s: s["monitor"]["alarm_active"], 5, "alarm")
    old_pid = tg.state()["monitor"]["pid"]
    recover(tg, "monitor-crash", "monitor")
    s = tg.wait(lambda st: st["monitor"]["pid"] != old_pid and st["monitor"]["progress"] > 0, 3, "new monitor")
    time.sleep(0.3)
    s = tg.state()
    ok = bool(s["monitor"]["alarm_active"]) and bool(s["alarm"]["active"])
    rep.check("REQ-10", "alarm_survives_restart", "alarm active in the new monitor",
              f"new monitor pid {s['monitor']['pid']}: alarm {'active' if ok else 'NOT active'}", ok)
    wait_clear(tg)


def test_crash_loop_backoff(tg, rep):
    print("crash_loop_backoff")
    time.sleep(10.5)  # start from a clean 10 s window
    backs = []
    for _ in range(6):
        backs.append(recover(tg, "monitor-crash", "monitor", gap=0.2)["recover_ms"])
    held = [e for e in tg.state()["events"] if "restarted 5 times" in e["text"]]
    ok = bool(held) and max(backs[:5]) <= 200 and 1900 <= backs[5] <= 2600
    rep.check("REQ-11", "crash_loop_backoff", "restarts 1–5 fast, 6th waits about 2 s",
              "back after " + ", ".join(f"{x:.0f}" for x in backs) + " ms", ok)


def write_report(path, rep, env, compare):
    lines = ["# Tickguard verification report", "",
             f"Generated by `tests/system_test.py` on {env['date']}.", "",
             "## Environment", "",
             "| Item | Value |", "| --- | --- |"]
    for k, v in env["items"]:
        lines.append(f"| {k} | {v} |")
    if not rep.timing_valid:
        lines += ["", f"> **Timing rows are not valid on this machine:** {rep.why_not}",
                  "> Functional rows (alarms, recovery, isolation) are still valid.",
                  "> Run on real hardware with root for timing results."]
    passed = sum(1 for r in rep.rows if r[4] == PASS)
    failed = sum(1 for r in rep.rows if r[4] == FAIL)
    na = sum(1 for r in rep.rows if r[4] == NA)
    lines += ["", "## Summary", "", f"**{passed} passed, {failed} failed, {na} not valid here.**", "",
              "| Requirement | Test | Limit | Measured | Result |", "| --- | --- | --- | --- | --- |"]
    for req, test, limit, measured, result in rep.rows:
        shown = {"PASS": "✅ PASS", "FAIL": "❌ FAIL", NA: "⚪ not valid here"}[result]
        lines.append(f"| {req} | `{test}` | {limit} | {measured} | {shown} |")

    lines += ["", "## Latency comparison", "",
              "Wake-up: scheduled time to the sensor waking up.",
              "End to end: scheduled time to the monitor finishing the sample. Deadline: 1 ms.", "",
              "| Condition | Wake p99 | Wake p99.9 | Wake max | End-to-end p99.9 | End-to-end max | Missed deadline |",
              "| --- | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for name, w, e in compare:
        miss = e["over"] / max(1, e["count"]) * 100
        lines.append(f"| {name} | {p(w['p99'])} | {p(w['p999'])} | {w['max']} µs | {p(e['p999'])} | {e['max']} µs | "
                     f"{e['over']} ({miss:.3f}%) |")
    lines += ["", "Requirements and limits: [requirements.md](requirements.md).", ""]
    with open(path, "w") as f:
        f.write("\n".join(lines))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build"))
    ap.add_argument("--port", type=int, default=8790)
    ap.add_argument("--out", default=os.path.join(ROOT, "docs", "verification-report.md"))
    ap.add_argument("--quick", action="store_true")
    args = ap.parse_args()

    secs = 4 if args.quick else 15
    trials = 2 if args.quick else 5

    vm = detect_vm()
    root = os.geteuid() == 0
    tg = Tickguard(args.build, args.port)
    s = tg.state()
    rt = bool(s["rt_permitted"]) and s["sensor"]["rt"] and s["monitor"]["rt"]
    why = None
    if vm:
        why = f"it is a virtual machine ({vm}). The hypervisor pauses the guest for milliseconds at a time."
    elif not rt:
        why = "the pipeline does not have real-time priority. Run as root."
    rep = Report(timing_valid=why is None, why_not=why)

    env = {"date": datetime.datetime.now().strftime("%Y-%m-%d %H:%M"), "items": [
        ("OS", f"{platform.system()} {platform.release()}"),
        ("CPU", f"{cpu_name()} ({os.cpu_count()} cores)"),
        ("Virtual machine", vm or "no"),
        ("Real-time priority", "yes (FIFO)" if rt else "no"),
        ("Running as root", "yes" if root else "no"),
        ("IPC back end", s["ipc"]),
        ("Sample period", f"{s['period_us']} µs"),
    ]}

    compare = []
    try:
        compare.append(test_baseline(tg, rep, secs, s["period_us"]))
        compare += test_cpu_load(tg, rep, secs)
        test_occlusion_alarm(tg, rep, trials)
        test_no_false_alarm(tg, rep, 8 if args.quick else 20)
        test_crash_recovery(tg, rep, trials)
        test_hang_recovery(tg, rep, max(2, trials - 2))
        test_producer_protection(tg, rep, s["period_us"])
        test_alarm_survives_restart(tg, rep)
        test_crash_loop_backoff(tg, rep)
    finally:
        tg.stop()

    write_report(args.out, rep, env, compare)
    print(f"\nreport: {os.path.relpath(args.out, os.getcwd())}")
    failed = [r for r in rep.rows if r[4] == FAIL]
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
