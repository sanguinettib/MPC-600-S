#include "src.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define CROSSINGS 64 // zero crossings a side
#define PER 1024     // table points between two crossings (linear between them: under -115 dB)
#define BETA 12.0    // Kaiser: about 120 dB
#define CUTOFF 0.94  // of half the lower rate: the transition ends at that half rate

static float table[CROSSINGS * PER + 2]; // one side of the kernel, t from 0 to CROSSINGS

static double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 60; k++) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

static void build(void) {
    double i0b = bessel_i0(BETA);
    for (int i = 0; i <= CROSSINGS * PER; i++) {
        double t = (double)i / PER, w = t / CROSSINGS, x = M_PI * t * CUTOFF;
        double win = w >= 1 ? 0 : bessel_i0(BETA * sqrt(1 - w * w)) / i0b;
        table[i] = (float)((x < 1e-9 ? 1 : sin(x) / x) * CUTOFF * win);
    }
    table[CROSSINGS * PER + 1] = 0;
}

struct src {
    int ch, ended;
    double step, scale; // input frames an output frame; the kernel's stretch (1, or less going down)
    int half;           // input frames the kernel reaches each side
    float *buf;         // input kept: frames base .. base + have
    long long base, have, cap, in_total, out_n;
};

struct src *src_new(double in_rate, double out_rate, int channels) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!(in_rate > 0) || !(out_rate > 0) || channels < 1) return 0;
    pthread_once(&once, build);
    struct src *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->ch = channels;
    s->step = in_rate / out_rate;
    s->scale = out_rate < in_rate ? out_rate / in_rate : 1.0;
    s->half = (int)ceil(CROSSINGS / s->scale);
    return s;
}

void src_free(struct src *s) {
    if (s) free(s->buf);
    free(s);
}

int src_push(struct src *s, const float *in, int frames) {
    if (frames <= 0) return 0;
    if (s->have + frames > s->cap) {
        long long cap = (s->have + frames) * 2 + 4096;
        float *b = realloc(s->buf, (size_t)cap * (size_t)s->ch * sizeof *b);
        if (!b) return -1;
        s->buf = b, s->cap = cap;
    }
    memcpy(s->buf + s->have * s->ch, in, (size_t)frames * (size_t)s->ch * sizeof *in);
    s->have += frames, s->in_total += frames;
    return 0;
}

void src_end(struct src *s) {
    s->ended = 1;
}

long long src_frames_out(double in_rate, double out_rate, long long frames_in) {
    return frames_in <= 0 ? 0 : (long long)ceil((double)frames_in * out_rate / in_rate - 1e-9);
}

int src_pull(struct src *s, float *out, int max_frames) {
    int n = 0;
    long long total = s->ended ? src_frames_out(s->step, 1.0, s->in_total) : 0;
    for (; n < max_frames; n++) {
        double t = (double)s->out_n * s->step; // where in the input, in frames
        long long centre = (long long)floor(t);
        if (s->ended ? s->out_n >= total : centre + s->half + 1 > s->in_total) break;
        long long lo = centre - s->half + 1, hi = centre + s->half;
        if (lo < 0) lo = 0; // before the start and after the end: silence
        if (hi > s->in_total - 1) hi = s->in_total - 1;
        double acc[8] = {0};
        int ch = s->ch < 8 ? s->ch : 8;
        for (long long k = lo; k <= hi; k++) {
            double x = fabs(t - (double)k) * s->scale * PER;
            int i = (int)x;
            if (i >= CROSSINGS * PER) continue;
            double h = table[i] + (x - i) * (table[i + 1] - table[i]);
            const float *f = s->buf + (k - s->base) * s->ch;
            for (int c = 0; c < ch; c++) acc[c] += h * f[c];
        }
        for (int c = 0; c < s->ch; c++) out[n * s->ch + c] = c < 8 ? (float)(acc[c] * s->scale) : 0;
        s->out_n++;
    }
    // Input no output will reach again can go.
    long long keep = (long long)floor((double)s->out_n * s->step) - s->half;
    if (keep - s->base > 65536) {
        long long drop = keep - s->base;
        memmove(s->buf, s->buf + drop * s->ch, (size_t)(s->have - drop) * (size_t)s->ch * sizeof *s->buf);
        s->base += drop, s->have -= drop;
    }
    return n;
}

int src_convert(const float *in, int frames, int channels, double in_rate, double out_rate, float **out) {
    *out = 0;
    struct src *s = src_new(in_rate, out_rate, channels);
    if (!s) return -1;
    long long want = src_frames_out(in_rate, out_rate, frames);
    float *o = malloc((size_t)(want > 0 ? want : 1) * (size_t)channels * sizeof *o);
    if (!o || want > 0x7fffffff || src_push(s, in, frames) < 0) {
        free(o), src_free(s);
        return -1;
    }
    src_end(s);
    int got = src_pull(s, o, (int)want);
    src_free(s);
    *out = o;
    return got;
}
