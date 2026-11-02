#include "check.h"
#include "tg/detector.h"
#include "tg/pressure.h"

static int feed(tg_detector *d, float v, int n) {
    int raised = 0;
    for (int i = 0; i < n; i++)
        if (tg_detector_update(d, v) == TG_DET_RAISED) raised++;
    return raised;
}

static void normal_pressure_never_alarms(void) {
    tg_detector d;
    tg_detector_init(&d);
    CHECK_EQ(feed(&d, 80, 5000), 0);
    CHECK(!d.alarm);
}

static void needs_ten_samples_in_a_row(void) {
    tg_detector d;
    tg_detector_init(&d);
    feed(&d, 400, TG_DET_WINDOW + TG_DET_DEBOUNCE - 2);
    CHECK(!d.alarm); /* judging starts once the window is full, then needs 10 in a row */
    feed(&d, 400, 1);
    CHECK(d.alarm);

    tg_detector_init(&d);
    feed(&d, 80, TG_DET_WINDOW);
    int at = -1;
    for (int i = 0; i < 100 && at < 0; i++)
        if (tg_detector_update(&d, 600) == TG_DET_RAISED) at = i;
    /* The median turns high after about half the window, then needs 10 more to debounce. */
    CHECK(at >= TG_DET_DEBOUNCE);
    CHECK(at < TG_DET_WINDOW + TG_DET_DEBOUNCE);
}

static void spike_during_ramp_does_not_alarm_early(void) {
    tg_detector d;
    tg_detector_init(&d);
    feed(&d, 240, 40);             /* rising, but below the limit */
    CHECK_EQ(feed(&d, 590, 4), 0); /* a 350 mmHg spike on top */
    CHECK_EQ(feed(&d, 240, 40), 0);
}

static void short_spike_is_rejected(void) {
    tg_detector d;
    tg_detector_init(&d);
    feed(&d, 80, 100);
    CHECK_EQ(feed(&d, 430, 4), 0); /* the largest spike the simulator makes: 4 samples */
    CHECK_EQ(feed(&d, 80, 100), 0);
}

static void alarm_latches_until_ack_and_low(void) {
    tg_detector d;
    tg_detector_init(&d);
    feed(&d, 80, 20);
    CHECK_EQ(feed(&d, 450, 50), 1);
    CHECK_EQ(tg_detector_ack(&d), TG_DET_NONE); /* still high: ack does not clear */
    CHECK(d.alarm);
    feed(&d, 80, 100); /* pressure back to normal, but no ack yet */
    CHECK(d.alarm);
    CHECK_EQ(tg_detector_ack(&d), TG_DET_CLEARED);
    CHECK(!d.alarm);
}

static void restore_sets_alarm(void) {
    tg_detector d;
    tg_detector_init(&d);
    tg_detector_restore(&d);
    CHECK(d.alarm);
    CHECK_EQ(feed(&d, 450, 50), 0); /* already active: no second raise */
}

static void simulator_spikes_never_alarm(void) {
    tg_pressure_sim s;
    tg_pressure_init(&s, 42);
    tg_detector d;
    tg_detector_init(&d);
    int spikes = 0, raised = 0;
    for (int i = 0; i < 120000; i++) { /* two minutes at 1 kHz */
        tg_pressure_sample p = tg_pressure_step(&s, 0.001, 0);
        spikes += p.artifact;
        raised += tg_detector_update(&d, p.measured) == TG_DET_RAISED;
    }
    CHECK(spikes > 100);
    CHECK_EQ(raised, 0);
}

static void occlusion_alarms_within_100_ms_of_crossing(void) {
    for (uint64_t seed = 1; seed <= 20; seed++) {
        tg_pressure_sim s;
        tg_pressure_init(&s, seed);
        tg_detector d;
        tg_detector_init(&d);
        for (int i = 0; i < 1000; i++)
            tg_detector_update(&d, tg_pressure_step(&s, 0.001, 0).measured);
        int crossed = -1, raised = -1;
        for (int i = 0; i < 2000 && raised < 0; i++) {
            tg_pressure_sample p = tg_pressure_step(&s, 0.001, 1);
            if (crossed < 0 && p.truth > TG_ALARM_MMHG) crossed = i;
            if (tg_detector_update(&d, p.measured) == TG_DET_RAISED) raised = i;
        }
        CHECK(crossed >= 0);
        CHECK(raised >= 0);
        CHECK(raised - crossed <= 100);
        CHECK(raised - crossed >= 0);
    }
}

static void simulator_is_deterministic(void) {
    tg_pressure_sim a, b;
    tg_pressure_init(&a, 7);
    tg_pressure_init(&b, 7);
    for (int i = 0; i < 1000; i++) {
        tg_pressure_sample x = tg_pressure_step(&a, 0.001, i > 500);
        tg_pressure_sample y = tg_pressure_step(&b, 0.001, i > 500);
        CHECK(x.measured == y.measured && x.truth == y.truth);
    }
}

int main(void) {
    RUN(normal_pressure_never_alarms);
    RUN(needs_ten_samples_in_a_row);
    RUN(short_spike_is_rejected);
    RUN(spike_during_ramp_does_not_alarm_early);
    RUN(alarm_latches_until_ack_and_low);
    RUN(restore_sets_alarm);
    RUN(simulator_spikes_never_alarm);
    RUN(occlusion_alarms_within_100_ms_of_crossing);
    RUN(simulator_is_deterministic);
    DONE("detector");
}
