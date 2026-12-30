/* SDK simulator only. Exercise the Y2 playback format and output errors without
 * opening any physical device. Record only frame counts and channel activity. */
#include "y2program.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

y2_sound *__real_y2_sound_open(y2_program *, int, int);
int __real_y2_sound_write(y2_sound *, const int16_t *, int);
void __real_y2_sound_close(y2_sound *);

static int opens, closes, frames, left, right;
static const char *mode;

int __real_y2_volume(y2_program *, int);
int __wrap_y2_volume(y2_program *p, int steps) {
    int level = __real_y2_volume(p, steps);
    if (getenv("Y2_TEST_AUDIO") && !strcmp(getenv("Y2_TEST_AUDIO"), "controls") && steps) {
        assert(steps == -2 || steps == 2);
        FILE *trace = fopen("volume.txt", "a");
        assert(trace);
        fprintf(trace, "%d\n", level);
        fclose(trace);
    }
    return level;
}

static long long opened_at;
static int pictures, previous, gap, first_sound = -1, starvation;

static long long now(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

void test_display_flip(void) {
    if (mode && !strcmp(mode, "pacing") && !closes) {
        int elapsed = (int)(now() - opened_at);
        if (pictures && elapsed - previous > gap) gap = elapsed - previous;
        previous = elapsed;
        ++pictures;
        // Model the synchronous page flip, plus a one-off slow display.
        usleep(pictures == 30 ? 125000 : 12000);
    }
}

static void report(void) {
    FILE *f = fopen("probe.txt", "w");
    assert(f);
    fprintf(f, "%d %d %d %d %d\n", opens, closes, frames, left, right);
    fclose(f);
    if (!strcmp(mode, "pacing")) {
        f = fopen("pacing.txt", "w");
        assert(f);
        fprintf(f, "%d %d %d %d %d\n", pictures, previous, gap, first_sound, starvation);
        fclose(f);
    }
}

y2_sound *__wrap_y2_sound_open(y2_program *p, int rate, int channels) {
    assert(rate == 44100 && channels == 2);
    if (!opens++) {
        mode = getenv("Y2_TEST_AUDIO");
        if (mode) atexit(report);
    }
    if (mode && !strcmp(mode, "busy") && opens < 3) { errno = EBUSY; return NULL; }
    if (mode && !strcmp(mode, "retry") && opens == 1) { errno = EINVAL; return NULL; }
    if (mode && !strcmp(mode, "refused")) { errno = EACCES; return NULL; }
    y2_sound *s = __real_y2_sound_open(p, rate, channels);
    opened_at = now();
    return s;
}

int __wrap_y2_sound_write(y2_sound *s, const int16_t *data, int count) {
    if (mode && !strcmp(mode, "disconnect") && frames > 4096) { errno = ENODEV; return -1; }
    int n = __real_y2_sound_write(s, data, count);
    for (int i = 0; i < n; ++i) {
        left |= data[2*i] != 0;
        right |= data[2*i+1] != 0;
    }
    if (n > 0 && mode && !strcmp(mode, "pacing")) {
        int elapsed = (int)(now() - opened_at);
        if (first_sound < 0) first_sound = elapsed;
        int late = elapsed - first_sound - frames * 1000 / 44100;
        if (late > starvation) starvation = late;
    }
    frames += n;
    return n;
}

void __wrap_y2_sound_close(y2_sound *s) {
    ++closes;
    __real_y2_sound_close(s);
}
