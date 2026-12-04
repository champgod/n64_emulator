/* Front-end audio time-stretching (src/stretch.c): not emulation, but the
   sound the user hears when emulation runs behind real time. */
#include "../src/stretch.h"
#include "test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static Stretch st;
static int16_t sin_in[2 * 64000], st_out[2 * 200000];

/* 2 s of a stereo sine (left f, right f * 1.5) at 32000 frames/s */
static void make_sine(double f, double amp) {
    for (int i = 0; i < 64000; i++) {
        sin_in[2 * i] = (int16_t)lrint(amp * sin(2 * M_PI * f * i / 32000.0));
        sin_in[2 * i + 1] = (int16_t)lrint(amp * sin(2 * M_PI * f * 1.5 * i / 32000.0));
    }
}

/* the input fed in VI-field-sized chunks (533 frames), as n64run does */
static size_t feed(double tempo, size_t from, size_t to, size_t at) {
    for (size_t i = from; i < to; i += 533) {
        size_t n = to - i < 533 ? to - i : 533;
        at += stretch_process(&st, sin_in + 2 * i, n, tempo, st_out + 2 * at, 200000 - at);
    }
    return at;
}

static void test_stretch_passthrough_exact(void) {
    make_sine(440, 12000);
    stretch_init(&st, 32000);
    size_t n = feed(1.0, 0, 64000, 0);
    CHECK_EQ(n, 64000);
    CHECK_EQ(memcmp(st_out, sin_in, 64000 * 4), 0);
}

/* zero crossings per second of channel c over frames [a, b) */
static double crossings(const int16_t *x, size_t a, size_t b, int c) {
    unsigned z = 0;
    for (size_t i = a + 1; i < b; i++)
        z += (x[2 * (i - 1) + (size_t)c] < 0) != (x[2 * i + (size_t)c] < 0);
    return z * 32000.0 / (double)(b - a);
}

static void test_stretch_slower_same_pitch(void) {
    static const double tempos[] = { 0.9, 0.75, 0.5 };
    for (unsigned k = 0; k < 3; k++) {
        double tempo = tempos[k];
        make_sine(440, 12000);
        stretch_init(&st, 32000);
        size_t n = feed(tempo, 0, 64000, 0);
        /* length: 1 / tempo times the input, less what is still held (at
           most a seek window plus a sequence of input) */
        double expect = 64000 / tempo;
        CHECK_EQ(n <= (size_t)(expect + 1), 1);
        CHECK_EQ(n >= (size_t)(expect - (0.055 * 32000) / tempo - 1), 1);
        /* exactly: the input consumed (all but what is held) is tempo times
           the output, to within a frame (added: a mutant dropping the
           fractional advance passed the bounds above) */
        CHECK_EQ(fabs((double)(64000 - st.in_n) - tempo * (double)n) < 1.0, 1);
        /* pitch: zero-crossing rate within 1% of 880/s (440 Hz) and 1320/s */
        double zl = crossings(st_out, 2000, n - 2000, 0), zr = crossings(st_out, 2000, n - 2000, 1);
        CHECK_EQ(fabs(zl - 880) < 8.8, 1);
        CHECK_EQ(fabs(zr - 1320) < 13.2, 1);
        /* level: RMS within 5% of the input's; no clicks: no step between
           frames above 1.2 times the sine's largest (amp * 2 pi f / rate) */
        double sum = 0, maxstep = 0;
        for (size_t i = 1; i < n; i++) {
            sum += (double)st_out[2 * i] * st_out[2 * i];
            double d = fabs((double)st_out[2 * i] - st_out[2 * i - 2]);
            if (d > maxstep) maxstep = d;
        }
        double rms = sqrt(sum / (double)(n - 1));
        CHECK_EQ(fabs(rms - 12000 / sqrt(2.0)) < 0.05 * 12000 / sqrt(2.0), 1);
        CHECK_EQ(maxstep < 1.2 * 12000 * 2 * M_PI * 440 / 32000, 1);
        if (k == 1) printf("    tempo 0.75: %zu frames, %.1f/%.1f crossings/s, rms %.0f, max step %.0f\n", n, zl, zr, rms, maxstep);
    }
}

/* Back to pass-through: everything held comes out first, then the input
   unchanged; the frames in and out account for the stretch. */
static void test_stretch_back_to_passthrough(void) {
    make_sine(300, 10000);
    stretch_init(&st, 32000);
    size_t n1 = feed(0.75, 0, 32000, 0);
    size_t held = (st.have_mid ? st.overlap : 0) + st.in_n;
    CHECK_EQ(held > 0, 1);
    size_t n2 = feed(1.0, 32000, 64000, n1);
    CHECK_EQ(n2, n1 + held + 32000); /* nothing held is lost (a mutant dropping it survived) */
    CHECK_EQ(memcmp(st_out + 2 * (n2 - 32000), sin_in + 2 * 32000, 32000 * 4), 0); /* the tail unchanged */
    CHECK_EQ(n2 > 32000 + 32000, 1);              /* the stretched part is longer than its input */
    /* a second stretch after pass-through starts afresh */
    size_t n3 = feed(0.75, 0, 16000, n2);
    CHECK_EQ(n3 > n2, 1);
}

/* No clicks where the sound cannot be aligned exactly: a 200 -> 2000 Hz
   sweep, so successive sequences never match perfectly and the cross-fade
   has to smooth the joins (a pure sine hid a missing cross-fade). The
   largest step must stay near the sweep's own largest (amp 2 pi f / rate
   at 2000 Hz). */
static void test_stretch_sweep_smooth(void) {
    const double amp = 8000;
    for (int i = 0; i < 64000; i++) {
        double t = i / 32000.0, ph = 2 * M_PI * (200 * t + (2000 - 200) / 4.0 * t * t); /* f = 200 + 900 t */
        sin_in[2 * i] = sin_in[2 * i + 1] = (int16_t)lrint(amp * sin(ph));
    }
    stretch_init(&st, 32000);
    size_t n = feed(0.6, 0, 64000, 0);
    double maxstep = 0, slope = amp * 2 * M_PI * 2000 / 32000;
    for (size_t i = 1; i < n; i++) {
        double d = fabs((double)st_out[2 * i] - st_out[2 * i - 2]);
        if (d > maxstep) maxstep = d;
    }
    printf("    sweep at tempo 0.6: max step %.0f (sweep's own up to %.0f)\n", maxstep, slope);
    CHECK_EQ(maxstep < 1.3 * slope, 1);
}

/* The policy against a simulated device: emulation makes 533 frames per
   field (32000/s at 60 fields/s) at speed 1, then 0.7 for 3 s, then 1
   again; the device plays 32000 frames per real second from the queue;
   the front end waits while over 80 ms is queued (as n64run). After the
   start, the queue must never run dry, the tempo must follow the dip and
   come back to exactly 1 (pass-through) once speed recovers. */
static void test_audio_ctl_dip(void) {
    AudioCtl c;
    audio_ctl_init(&c);
    double queued = 60, t = 0, min_q = 1e9, min_tempo = 1;
    int final_pass = 0, dry = 0;
    for (int field = 0; field < 60 * 10; field++) {
        double speed = (t >= 3 && t < 6) ? 0.7 : 1.0;
        double dt = (533.0 / 32000.0) / speed;            /* real time this field took */
        queued -= dt * 1000;                              /* the device played meanwhile */
        if (queued <= 0) { dry++; queued = 0; }
        double tempo = audio_ctl_tempo(&c, speed, queued, 40);
        queued += 533.0 / tempo / 32.0;                   /* frames out = in / tempo; 32 frames per ms */
        while (queued > 80) { queued -= 1; t += 0.001; }  /* pacing wait */
        t += dt;
        if (field > 30 && queued < min_q) min_q = queued;
        if (tempo < min_tempo) min_tempo = tempo;
        if (t > 8) final_pass += tempo == 1.0;
    }
    printf("    dip to 0.7 for 3 s: queue never below %.1f ms, tempo down to %.3f\n", min_q, min_tempo);
    CHECK_EQ(dry, 0);
    CHECK_EQ(min_q > 5, 1);
    CHECK_EQ(min_tempo < 0.75 && min_tempo >= 0.5, 1);
    CHECK_EQ(final_pass > 60, 1); /* pass-through again after the dip */
}

/* out_cap limits what is written; tempo below 0.25 is taken as 0.25 */
static void test_stretch_limits(void) {
    make_sine(440, 12000);
    stretch_init(&st, 32000);
    size_t n = stretch_process(&st, sin_in, 4000, 1.0, st_out, 100);
    CHECK_EQ(n, 100);
    stretch_init(&st, 32000);
    size_t a = feed(0.1, 0, 8000, 0);
    stretch_init(&st, 32000);
    size_t b = feed(0.25, 0, 8000, 0);
    CHECK_EQ(a, b);
}

void run_stretch_tests(void) {
    RUN(test_stretch_passthrough_exact);
    RUN(test_stretch_slower_same_pitch);
    RUN(test_stretch_back_to_passthrough);
    RUN(test_stretch_sweep_smooth);
    RUN(test_stretch_limits);
    RUN(test_audio_ctl_dip);
}
