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
    float ring[2][READER_TAPS]; // each step's part still to come, by output sample
};

extern float reader_step[READER_PHASES + 1][READER_TAPS]; // the band-limited step, less 1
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
