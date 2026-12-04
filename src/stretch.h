/*
 * Audio time-stretching for the front end (not part of the emulated
 * system): when emulation runs slower than real time, its sound is played
 * longer at the same pitch, so it stays continuous instead of stopping
 * and starting.
 *
 * Method: SOLA (synchronous overlap-add), as in SoundTouch's TDStretch.
 * Sequences of `seq` frames are taken from the input; each one starts at
 * the offset (within a `seek` window) whose first `overlap` frames best
 * match the tail of the previous sequence (normalized cross-correlation),
 * and the two are cross-faded over `overlap` frames. Input advances by
 * tempo * (seq - overlap) frames per (seq - overlap) frames of output, so
 * the output is 1 / tempo times as long. At tempo 1 the input is passed
 * through unchanged.
 */
#ifndef STRETCH_H
#define STRETCH_H

#include <stddef.h>
#include <stdint.h>

#define STRETCH_MAX_IN 32768u /* input frames held */
#define STRETCH_MAX_OVERLAP 2048u

typedef struct Stretch {
    unsigned rate, seq, overlap, seek; /* frames */
    float in[STRETCH_MAX_IN][2];
    size_t in_n;
    double skip_frac;
    float mid[STRETCH_MAX_OVERLAP][2]; /* tail of the last sequence, to cross-fade */
    int have_mid;
} Stretch;

/* Sequence 40 ms, overlap 8 ms, seek window 15 ms at `rate` frames/s. */
void stretch_init(Stretch *st, unsigned rate);

/* Takes n stereo frames (interleaved L, R) and writes at most out_cap
   frames; returns the number written. tempo in [0.25, 1]: input frames
   consumed per output frame (1: pass-through, after any frames still held
   from stretching). Frames that do not fit in `out` are dropped. */
size_t stretch_process(Stretch *st, const int16_t *in, size_t n, double tempo, int16_t *out, size_t out_cap);

/* When to stretch and by how much (front-end policy). speed: emulated
   samples made per real second / rate, for the latest chunk; queued_ms:
   sound waiting in the device. Smooths speed; stretches when it drops
   below 0.97 or the queue below target / 2, until speed is back to 0.995
   with target queued; tempo = smoothed speed, lowered up to 10% more
   while the queue is under target (to refill it), in [0.5, 0.995];
   otherwise 1 (pass-through). */
typedef struct AudioCtl {
    double speed_ema;
    int stretching;
} AudioCtl;
void audio_ctl_init(AudioCtl *c);
double audio_ctl_tempo(AudioCtl *c, double speed, double queued_ms, double target_ms);

#endif
