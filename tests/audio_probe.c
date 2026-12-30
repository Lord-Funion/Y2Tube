/* SDK simulator only. Exercise the Y2 playback format and output errors without
 * opening any physical device. Record only frame counts and channel activity. */
#include "y2program.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

y2_sound *__real_y2_sound_open(y2_program *, int, int);
int __real_y2_sound_write(y2_sound *, const int16_t *, int);
void __real_y2_sound_close(y2_sound *);

static int opens, closes, frames, left, right;
static const char *mode;

static void report(void) {
    FILE *f = fopen("probe.txt", "w");
    assert(f);
    fprintf(f, "%d %d %d %d %d\n", opens, closes, frames, left, right);
    fclose(f);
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
    return __real_y2_sound_open(p, rate, channels);
}

int __wrap_y2_sound_write(y2_sound *s, const int16_t *data, int count) {
    if (mode && !strcmp(mode, "disconnect") && frames > 4096) { errno = ENODEV; return -1; }
    int n = __real_y2_sound_write(s, data, count);
    for (int i = 0; i < n; ++i) {
        left |= data[2*i] != 0;
        right |= data[2*i+1] != 0;
    }
    frames += n;
    return n;
}

void __wrap_y2_sound_close(y2_sound *s) {
    ++closes;
    __real_y2_sound_close(s);
}
