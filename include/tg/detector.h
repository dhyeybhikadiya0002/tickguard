/*
 * Occlusion detector.
 *
 * 1. Moving median over 20 samples (20 ms) removes noise and ignores short spikes.
 * 2. The median must stay above 300 mmHg for 10 samples in a row.
 * 3. The alarm latches. It clears only when someone acknowledges it
 *    and the median is back below 250 mmHg.
 */
#ifndef TG_DETECTOR_H
#define TG_DETECTOR_H

#define TG_DET_WINDOW 20
#define TG_DET_DEBOUNCE 10
#define TG_ALARM_MMHG 300.0f
#define TG_CLEAR_MMHG 250.0f

typedef struct {
    float buf[TG_DET_WINDOW];
    int n;
    int idx;
    int over;
    int alarm;
    float filtered;
} tg_detector;

enum { TG_DET_NONE = 0, TG_DET_RAISED = 1, TG_DET_CLEARED = 2 };

void tg_detector_init(tg_detector *d);
/* Feeds one sample. Returns TG_DET_RAISED when the alarm turns on. */
int tg_detector_update(tg_detector *d, float value);
/* Acknowledge. Returns TG_DET_CLEARED if the alarm turned off, else TG_DET_NONE. */
int tg_detector_ack(tg_detector *d);
/* After a restart: put back an alarm that was active before. */
void tg_detector_restore(tg_detector *d);

#endif
