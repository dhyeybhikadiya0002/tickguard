#include "tg/detector.h"

#include <string.h>

void tg_detector_init(tg_detector *d) { memset(d, 0, sizeof *d); }

int tg_detector_update(tg_detector *d, float value) {
    d->buf[d->idx] = value;
    d->idx = (d->idx + 1) % TG_DET_WINDOW;
    if (d->n < TG_DET_WINDOW) d->n++;

    /*
     * Moving median. A spike shorter than half the window cannot move the median,
     * so it can never raise an alarm, even on top of a rising pressure.
     * Insertion sort of 20 values: about 200 steps, constant time.
     */
    float v[TG_DET_WINDOW] = {0};
    for (int i = 0; i < d->n; i++) {
        float x = d->buf[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    d->filtered = (d->n % 2) ? v[d->n / 2] : 0.5f * (v[d->n / 2 - 1] + v[d->n / 2]);

    if (d->n < TG_DET_WINDOW) return TG_DET_NONE; /* not enough data yet */

    d->over = d->filtered > TG_ALARM_MMHG ? d->over + 1 : 0;
    if (!d->alarm && d->over >= TG_DET_DEBOUNCE) {
        d->alarm = 1;
        return TG_DET_RAISED;
    }
    return TG_DET_NONE;
}

int tg_detector_ack(tg_detector *d) {
    if (d->alarm && d->filtered < TG_CLEAR_MMHG) {
        d->alarm = 0;
        d->over = 0;
        return TG_DET_CLEARED;
    }
    return TG_DET_NONE;
}

void tg_detector_restore(tg_detector *d) { d->alarm = 1; }
