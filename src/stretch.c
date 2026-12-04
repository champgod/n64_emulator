/* Audio time-stretching (SOLA); see stretch.h. */
#include "stretch.h"

#include <math.h>
#include <string.h>

void stretch_init(Stretch *st, unsigned rate) {
    memset(st, 0, sizeof *st);
    st->rate = rate;
    st->seq = rate * 40u / 1000u;
    st->overlap = rate * 8u / 1000u;
    st->seek = rate * 15u / 1000u;
    if (st->overlap > STRETCH_MAX_OVERLAP) st->overlap = STRETCH_MAX_OVERLAP;
    if (st->overlap < 8) st->overlap = 8;
    if (st->seq < 2 * st->overlap + 8) st->seq = 2 * st->overlap + 8;
    if (st->seek < 1) st->seek = 1;
}

static int16_t to16(float v) {
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

static void put(int16_t *out, size_t out_cap, size_t *k, float l, float r) {
    if (*k < out_cap) {
        out[2 * *k] = to16(l);
        out[2 * *k + 1] = to16(r);
    }
    (*k)++;
}

/* Offset in [0, seek) where in[off..off+overlap) best continues mid. */
static unsigned best_offset(const Stretch *st) {
    unsigned best = 0;
    double best_c = -1e300;
    for (unsigned off = 0; off < st->seek; off++) {
        double c = 0, norm = 0;
        for (unsigned i = 0; i < st->overlap; i++) {
            double m = (double)st->mid[i][0] + st->mid[i][1];
            double x = (double)st->in[off + i][0] + st->in[off + i][1];
            c += m * x;
            norm += x * x;
        }
        c = norm > 0 ? c / sqrt(norm) : 0;
        if (c > best_c) { best_c = c; best = off; }
    }
    return best;
}

size_t stretch_process(Stretch *st, const int16_t *in, size_t n, double tempo, int16_t *out, size_t out_cap) {
    size_t k = 0;
    if (tempo >= 1.0) {
        /* pass-through: first whatever stretching still holds */
        if (st->have_mid)
            for (unsigned i = 0; i < st->overlap; i++) put(out, out_cap, &k, st->mid[i][0], st->mid[i][1]);
        for (size_t i = 0; i < st->in_n; i++) put(out, out_cap, &k, st->in[i][0], st->in[i][1]);
        st->have_mid = 0;
        st->in_n = 0;
        st->skip_frac = 0;
        for (size_t i = 0; i < n; i++) put(out, out_cap, &k, in[2 * i], in[2 * i + 1]);
        return k < out_cap ? k : out_cap;
    }
    if (tempo < 0.25) tempo = 0.25;
    for (size_t i = 0; i < n; i++) {
        if (st->in_n == STRETCH_MAX_IN) { /* full: drop the oldest frame */
            memmove(st->in[0], st->in[1], (STRETCH_MAX_IN - 1) * sizeof st->in[0]);
            st->in_n--;
        }
        st->in[st->in_n][0] = in[2 * i];
        st->in[st->in_n][1] = in[2 * i + 1];
        st->in_n++;
    }
    const unsigned seq = st->seq, ov = st->overlap;
    while (st->in_n >= (size_t)st->seek + seq) {
        unsigned off = 0;
        if (!st->have_mid) {
            for (unsigned i = 0; i < seq - ov; i++) put(out, out_cap, &k, st->in[i][0], st->in[i][1]);
        } else {
            off = best_offset(st);
            for (unsigned i = 0; i < ov; i++) { /* linear cross-fade from the last tail */
                float w = (float)i / (float)ov;
                put(out, out_cap, &k, st->mid[i][0] * (1 - w) + st->in[off + i][0] * w,
                    st->mid[i][1] * (1 - w) + st->in[off + i][1] * w);
            }
            for (unsigned i = off + ov; i < off + seq - ov; i++) put(out, out_cap, &k, st->in[i][0], st->in[i][1]);
        }
        memcpy(st->mid, st->in[off + seq - ov], ov * sizeof st->mid[0]);
        st->have_mid = 1;
        double skip = tempo * (double)(seq - ov) + st->skip_frac;
        size_t adv = (size_t)skip;
        st->skip_frac = skip - (double)adv;
        memmove(st->in[0], st->in[adv], (st->in_n - adv) * sizeof st->in[0]);
        st->in_n -= adv;
    }
    return k < out_cap ? k : out_cap;
}

void audio_ctl_init(AudioCtl *c) {
    c->speed_ema = 1.0;
    c->stretching = 0;
}

double audio_ctl_tempo(AudioCtl *c, double speed, double queued_ms, double target_ms) {
    if (speed > 1.5) speed = 1.5;
    if (speed < 0) speed = 0;
    c->speed_ema += 0.15 * (speed - c->speed_ema);
    if (c->stretching ? (c->speed_ema >= 0.995 && queued_ms >= target_ms)
                      : (c->speed_ema < 0.97 || queued_ms < target_ms / 2))
        c->stretching = !c->stretching;
    if (!c->stretching)
        return 1.0;
    double tempo = c->speed_ema * (queued_ms < target_ms ? 0.9 + 0.1 * queued_ms / target_ms : 1.0);
    return tempo > 0.995 ? 0.995 : tempo < 0.5 ? 0.5 : tempo;
}
