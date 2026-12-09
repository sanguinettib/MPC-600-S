// The clocked reader: a sound played as a DAC on its own clock would play it. Each clock edge
// fetches a value and holds it until the next; the staircase that makes is put on the engine's
// sample grid band-limited (each step is the integral of a windowed sinc), so the hold's droop and
// the images below half the engine's rate are there, as from the real thing, and nothing above
// folds back. See docs/audio-architecture.md, section 5.
//
// Two clocks. VARIABLE: the clock is the sound's rate times the pitch, every stored sample out
// once (pitching up never aliases; pitching down brings the images into hearing). FIXED: one
// clock for the whole engine, the sound stepped through in 4.12 fixed point at that clock
// (pitching up drops samples and aliases, pitching down repeats them).
#ifndef READER_H
#define READER_H

#include <math.h>
#include <stdint.h>

enum { READER_NATIVE, READER_VARIABLE, READER_FIXED, READER_MODES };

#define READER_TAPS 32               // the step's length in output samples; its delay is half of it
#define READER_DELAY (READER_TAPS / 2)
#define READER_PHASES 128            // where in an output sample an edge falls, interpolated between
#define READER_MAX_EDGES 8           // the variable clock's most edges in an output sample (above: samples are skipped)
#define READER_CLOCK_MIN 8000
#define READER_CLOCK_MAX 48000
#define READER_BITS_MIN 8

struct reader {
    int mode;      // READER_*, taken when the note starts
    int clock_hz;  // FIXED: the clock
    int head;
    int ended;     // the sound is over: output samples still to come (the last step's tail)
    double next;   // output samples until the next edge (0 or less: due)
    float held[2]; // what the DAC holds now
    long memo_k;   // FIXED: the machine's sample last worked out (1 + its number; 0 none), its value,
    float memo[2], memo_next[2]; // and (has_next) the one after it, for SMOOTH pitch
    int has_next;
    float ring[2][READER_TAPS]; // each step's part still to come, by output sample
};

extern float reader_step[READER_PHASES + 1][READER_TAPS]; // the band-limited step, less 1

// ---- The FIXED reader's machine ----
//
// What the machine holds of a sound is never stored: sample k of it is worked out from the sound
// itself when the clock asks for it. The same k always gives the same value, so it is exactly
// what a stored copy would play, with nothing to make, keep or throw away, and the machine can
// change while notes sound. A sample is the sound through the machine's input filter at that
// instant, with (if set) its converter's noise, rounded to its bits.
enum { MACHINE_IN_CLEAN, MACHINE_IN_ANALOG, MACHINE_IN_OFF, MACHINE_INS };
#define MACHINE_PER 256      // table points in one period of the lower rate
#define MACHINE_CROSSINGS 24 // CLEAN: a windowed sinc, this many zero crossings a side
#define MACHINE_ANALOG_LEN 16 // ANALOG: the filter's ringing, this many periods long
extern float machine_clean[MACHINE_CROSSINGS * MACHINE_PER + 2];
extern float machine_analog[MACHINE_ANALOG_LEN * MACHINE_PER + 2];

struct machine {
    int clock_hz, bits, in_filter, noise;
    int smooth; // pitch: 0 the sample at or before the place, 1 a line between it and the next
};

// The last of it: the converter's noise and its bits.
static inline float machine_word(const struct machine *m, float v, long k, int c, long frames) {
    float q = (float)(1 << (m->bits - 1)), top = (q - 1) / q;
    if (m->noise) { // about a step of it, the same each time this sample is asked for, as if stored (frames: a sound's own)
        uint32_t x = ((uint32_t)k * 2u + (uint32_t)c) * 0x9e3779b9u + (uint32_t)frames * 0x85ebca6bu;
        x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu, x ^= x >> 16;
        v += ((float)(x & 0xffff) + (float)(x >> 16) - 65535.0f) / 32768.0f / q;
    }
    if (m->bits < 16 || m->noise) {
        v = roundf(v * q) / q;
        v = v > top ? top : v < -1.0f ? -1.0f : v;
    }
    return v;
}

// Sample k of `frames` frames of `ch` channels at `rate`, as the machine holds it. (The plain
// way; the engine has a faster one for the middle of a sound, checked against this.)
static inline void machine_fetch(const struct machine *m, const float *data, long frames, int ch, int rate, long k, float *l, float *r) {
    double per = (double)rate / m->clock_hz, t = (double)k * per; // the sound's frames to one of the machine's; where k is in it
    double acc[2] = {0, 0};
    if (rate == m->clock_hz || m->in_filter == MACHINE_IN_OFF) { // already the machine's own, or taken as it is (what does not fit folds back)
        long j = (long)(t + 0.5);
        j = j < 0 ? 0 : j >= frames ? frames - 1 : j;
        acc[0] = data[j * ch], acc[1] = data[j * ch + ch - 1];
    } else {
        double scale = per > 1 ? 1 / per : 1; // the filter is set by the lower of the two rates
        const float *tab = m->in_filter == MACHINE_IN_ANALOG ? machine_analog : machine_clean;
        long lo, hi, len;
        if (m->in_filter == MACHINE_IN_ANALOG) { // what has been: a filter that rings after, never before
            len = MACHINE_ANALOG_LEN * MACHINE_PER;
            hi = (long)floor(t), lo = (long)ceil(t - MACHINE_ANALOG_LEN / scale);
        } else {
            len = MACHINE_CROSSINGS * MACHINE_PER;
            hi = (long)floor(t + MACHINE_CROSSINGS / scale), lo = (long)ceil(t - MACHINE_CROSSINGS / scale);
        }
        if (lo < 0) lo = 0;
        if (hi > frames - 1) hi = frames - 1;
        double us = scale * MACHINE_PER;
        for (long j = lo; j <= hi; j++) {
            double u = fabs(t - (double)j) * us;
            long i = (long)u;
            if (i >= len) continue;
            double h = tab[i] + (u - (double)i) * (tab[i + 1] - tab[i]);
            acc[0] += h * data[j * ch];
            if (ch == 2) acc[1] += h * data[j * 2 + 1];
        }
        acc[0] *= scale, acc[1] *= scale;
        if (ch != 2) acc[1] = acc[0];
    }
    *l = machine_word(m, (float)acc[0], k, 0, frames);
    *r = ch == 2 ? machine_word(m, (float)acc[1], k, 1, frames) : *l;
}

void reader_init(void);                                   // builds it (once; any thread, before audio)

// A clock edge `ago` output samples (0 up to 1) before the output sample about to be read: the
// DAC goes to l (and r).
static inline void reader_edge(struct reader *rd, double ago, float l, float r, int stereo) {
    float ph = (float)ago * READER_PHASES;
    int p = (int)ph;
    if (p < 0) p = 0, ph = 0;
    if (p >= READER_PHASES) p = READER_PHASES - 1, ph = READER_PHASES;
    float f = ph - (float)p;
    const float *a = reader_step[p], *b = reader_step[p + 1];
    float v[2] = {l, r};
    for (int c = 0; c <= (stereo != 0); c++) {
        float d = v[c] - rd->held[c];
        if (d == 0.0f) continue;
        rd->held[c] = v[c];
        float *ring = rd->ring[c];
        int h = rd->head;
        for (int j = 0; j < READER_TAPS; j++) ring[(h + j) & (READER_TAPS - 1)] += d * (a[j] + f * (b[j] - a[j]));
    }
}

// The next output sample.
static inline void reader_out(struct reader *rd, float *l, float *r, int stereo) {
    int h = rd->head;
    *l = rd->held[0] + rd->ring[0][h];
    rd->ring[0][h] = 0;
    if (stereo) {
        *r = rd->held[1] + rd->ring[1][h];
        rd->ring[1][h] = 0;
    } else {
        *r = *l;
    }
    rd->head = (h + 1) & (READER_TAPS - 1);
}

#endif
