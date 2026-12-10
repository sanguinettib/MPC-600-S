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
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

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
    int head;
    int ended;     // the sound is over: output samples still to come (the last step's tail)
    double next;   // output samples until the next edge (0 or less: due)
    float held[2]; // what the DAC holds now
    long memo_k;   // FIXED: the machine's sample last worked out (1 + its number; 0 none), and its value
    float memo[2];
    long win_k;    // a machine that interpolates: the six samples about the position (3 + the first's number, which is -2 at the least; 0 none)
    float win[6][2];
    float de[2]; // FIXED, a machine with emphasis: the playback cut's state, each side
    unsigned memo_gen; // the machine it was worked out for (the engine counts its changes)
    float ring[2][READER_TAPS * 2]; // each step's part still to come, by output sample, from head on
};

extern float reader_step[READER_PHASES + 1][READER_TAPS]; // the band-limited step, less 1

// ---- The FIXED reader's machine ----
//
// What the machine holds of a sound is never stored: sample k of it is worked out from the sound
// itself when the clock asks for it. The same k always gives the same value, so it is exactly
// what a stored copy would play, with nothing to make, keep or throw away, and the machine can
// change while notes sound. A sample is the sound through the machine's input filter at that
// instant, with its input stage's noise, as its converter's word.
enum { MACHINE_IN_CLEAN, MACHINE_IN_ANALOG, MACHINE_IN_OFF, MACHINE_INS };
#define MACHINE_NOISE_MIN 54 // the loudest noise, dB below full scale
#define MACHINE_NOISE_MAX 96 // the quietest
#define MACHINE_PER 256 // table points in one period of the lower rate
// A filter as its answer to an impulse, tabulated from `pre` periods before the impulse to `post`
// after it (periods of the lower of the two rates). CLEAN is a windowed sinc, as much before as
// after. ANALOG is an analog filter's: nothing before, ringing after. ANALOG for a sound whose
// rate is near the machine's is the same filter with what lies above half the machine's clock
// taken off first (machine_analog_near): such a sound has nothing up there for the filter to let
// through, and a table that reaches up there cannot be read at so few points without the reading
// itself putting a tone in (the difference of the two rates: 4.1 kHz for 44.1 kHz on 40 kHz).
// Emphasis, as the MPC60 has it (its service manual's block diagram): an analog treble boost ahead
// of the converter, and the matching cut on every output after the DAC and its low-pass. The sound
// comes out level, and what the stored word and the reading add comes out duller. The cut is an
// op-amp with 47k across (6.8k in series with 1200 pF) in its feedback (ADC board, IC8 and IC9):
// 3 dB down at 2.47 kHz, levelling off 18 dB down (2.5 dB at 2.2 kHz, 9 dB at 6.7 kHz, 15 dB at
// 20 kHz). Here it is one pole and one zero at the machine's clock, within 0.2 dB of that curve
// up to 18 kHz at 40 kHz, on each sample a voice's clock puts out:
//   s[n] = x[n] + A s[n-1];  y[n] = B0 s[n] + B1 s[n-1]
// (MAME's L4003 runs a filter of the same kind per voice, 1.3 dB shallower, from the MPC3000's code
// for bringing MPC60 sounds in.) The boost is its exact inverse, as a few weights a machine period
// apart (it dies away at once), in the input filter's weights.
#define MACHINE_DE_A 0.668
#define MACHINE_DE_B0 1.0
#define MACHINE_DE_B1 0.035
#define MACHINE_DE_DC ((MACHINE_DE_B0 + MACHINE_DE_B1) / (1 - MACHINE_DE_A)) // its gain for a steady level: taken out
#define MACHINE_PRE_TAPS 6
extern double machine_pre[MACHINE_PRE_TAPS];

// Pitch SMOOTH: the MPC60's way of reading between its samples. Its sound chip (the L4003) weighs
// six samples, two before the position to three after, by weights it looks up for 2048 places
// between two samples: 12-bit numbers that add up to 1944 at every place (the two "voice" ROMs,
// which are that table and nothing else). The table is a sinc through a four-term cosine window;
// machine_interp_w is that formula, rounded and made to add up as the ROM's are, which gives the
// ROM's numbers to within 4 of 1944 (93 in 100 to within 1). It lets through all a sample has:
// 2 dB down at 15 kHz, 6 dB at 20 kHz, and 14 dB at 25 kHz, so images and folding are quiet, not gone.
#define MACHINE_INTERP_TAPS 6
#define MACHINE_INTERP_PHASES 2048
#define MACHINE_INTERP_UNIT 1944
extern float machine_interp_w[MACHINE_INTERP_PHASES][MACHINE_INTERP_TAPS];

struct machine_kernel {
    const float *tab;
    int pre, post;
};
#define MACHINE_CROSSINGS 24
#define MACHINE_ANALOG_LEN 16
#define MACHINE_NEAR_REACH 25 // the taking off's own reach, each side
#define MACHINE_NEAR 1.5      // "near": the sound's rate under this many times the machine's
extern float machine_clean[2 * MACHINE_CROSSINGS * MACHINE_PER + 2];
extern float machine_analog[MACHINE_ANALOG_LEN * MACHINE_PER + 2];
extern float machine_analog_near[(MACHINE_ANALOG_LEN + 2 * MACHINE_NEAR_REACH) * MACHINE_PER + 2];

struct machine {
    int clock_hz, bits, in_filter;
    int compand;  // 8 bits on a curve (mu-law, 255): small steps for quiet sound, large for loud, as the 8-bit machines' converters
    float noise;  // the noise of what is ahead of the converter, RMS, full scale 1 (0: none)
    int interp; // pitch: 0 the nearest stored sample (stepped), 1 six samples through machine_interp_w (the MPC60, the 16-bit machines)
    int emph; // emphasis: treble raised ahead of the converter (MACHINE_PRE), cut again as each voice plays (MACHINE_DE_*)
};

// The last of it, in the order of the hardware: the noise of the input stage is in the signal
// when the converter takes it, so it is added before the rounding (where it also does a dither's
// work: steps of a quiet sound become hiss, not grit), and it is part of what is stored: the same
// each time this sample is asked for. Then the converter's word: `bits` even steps, or 8 bits
// on the mu-law curve.
#define MACHINE_MU 255.0f
static inline float machine_word(const struct machine *m, float v, long k, int c, long frames) {
    if (m->noise > 0) { // close to Gaussian: four 16-bit draws (frames: each sound its own)
        uint32_t x = ((uint32_t)k * 2u + (uint32_t)c) * 0x9e3779b9u + (uint32_t)frames * 0x85ebca6bu, y;
        x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu, x ^= x >> 16;
        y = x * 0x9e3779b9u + 0x7f4a7c15u, y ^= y >> 16, y *= 0x7feb352du, y ^= y >> 15;
        float sum = (float)(x & 0xffff) + (float)(x >> 16) + (float)(y & 0xffff) + (float)(y >> 16);
        v += (sum - 131070.0f) * (1.0f / 37837.2f) * m->noise;
    }
    if (m->compand) {
        float a = fabsf(v) > 1 ? 1 : fabsf(v);
        float code = roundf(logf(1 + MACHINE_MU * a) * (127.0f / 5.5451774f)); // 0..127: ln(256) is 5.545
        a = (expf(code * (5.5451774f / 127.0f)) - 1) / MACHINE_MU;
        return v < 0 ? -a : a;
    }
    if (m->bits < 16 || m->noise > 0) {
        float q = (float)(1 << (m->bits - 1)), top = (q - 1) / q;
        v = roundf(v * q) / q;
        // (With emphasis a bright sound at full level goes over the top: it is let through at the
        // same steps, as recorded with the level set for it, not clipped.)
        if (!m->emph) v = v > top ? top : v < -1.0f ? -1.0f : v;
    }
    return v;
}

// The filter a sound at `rate` goes through to become the machine's samples. The machine's own
// input filter is for what its clock cannot hold, so it is for sounds above its rate. A sound
// below it is first of all a signal to be put back together between its samples (what came out
// of whatever played it to the machine): that is always the clean filter, at the sound's own
// rate, or the sound's images would come through the gentle ANALOG one, and all of them with OFF.
static inline int machine_filter_for(const struct machine *m, int rate) {
    return rate < m->clock_hz ? MACHINE_IN_CLEAN : m->in_filter;
}

// The filter's table for a sound at `rate`; tab NULL when there is nothing to filter (the sound is
// at the machine's rate, or In Filter is OFF: the nearest frame is taken as it is).
static inline struct machine_kernel machine_kernel_for(const struct machine *m, int rate) {
    int filter = machine_filter_for(m, rate);
    if (rate == m->clock_hz || filter == MACHINE_IN_OFF) return (struct machine_kernel){0, 0, 0};
    if (filter == MACHINE_IN_CLEAN) return (struct machine_kernel){machine_clean, MACHINE_CROSSINGS, MACHINE_CROSSINGS};
    if (rate < MACHINE_NEAR * m->clock_hz) return (struct machine_kernel){machine_analog_near, MACHINE_NEAR_REACH, MACHINE_ANALOG_LEN + MACHINE_NEAR_REACH};
    return (struct machine_kernel){machine_analog, 0, MACHINE_ANALOG_LEN};
}

// The kernel's weight for a frame `d` frames before the instant (after it: negative), the lower
// rate `scale` of the sound's.
static inline double machine_weight(const struct machine_kernel *kn, double d, double scale) {
    double u = (d * scale + kn->pre) * MACHINE_PER;
    if (u < 0 || u >= (double)((kn->pre + kn->post) * MACHINE_PER)) return 0;
    long i = (long)u;
    return (kn->tab[i] + (u - (double)i) * (kn->tab[i + 1] - kn->tab[i])) * scale;
}

// The same with the machine's emphasis, if it has it: the weight of the frame for the sample at
// this instant and, through the raising's weights, for those a few machine periods (`per` frames) before.
static inline double machine_weight_for(const struct machine *m, const struct machine_kernel *kn, double d, double scale, double per) {
    if (!m->emph) return machine_weight(kn, d, scale);
    double w = 0;
    for (int n = 0; n < MACHINE_PRE_TAPS; n++) w += machine_pre[n] * machine_weight(kn, d - n * per, scale);
    return w;
}

// Sample k of `frames` frames of `ch` channels at `rate`, as the machine holds it. (The plain
// way; the engine has a faster one for the middle of a sound, checked against this.)
static inline void machine_fetch(const struct machine *m, const float *data, long frames, int ch, int rate, long k, float *l, float *r) {
    double per = (double)rate / m->clock_hz, t = (double)k * per; // the sound's frames to one of the machine's; where k is in it
    double acc[2] = {0, 0};
    struct machine_kernel kn = machine_kernel_for(m, rate);
    int taps = m->emph ? MACHINE_PRE_TAPS : 1;
    if (!kn.tab) { // the nearest frame (and with emphasis those nearest the instants before)
        for (int n = 0; n < taps; n++) {
            long j = (long)floor(t - n * per + 0.5);
            double c = m->emph ? machine_pre[n] : 1;
            j = j < 0 ? 0 : j >= frames ? frames - 1 : j;
            acc[0] += c * data[j * ch], acc[1] += c * data[j * ch + ch - 1];
        }
    } else {
        double scale = per > 1 ? 1 / per : 1; // the filter is set by the lower of the two rates
        long lo = (long)ceil(t - (taps - 1) * per - kn.post / scale), hi = (long)floor(t + kn.pre / scale);
        double sum = 0; // the weights add up to one (as the engine's banks' do): a steady level stays steady
        for (long j = lo; j <= hi; j++) sum += machine_weight_for(m, &kn, t - (double)j, scale, per);
        double g = sum > 0.5 ? 1 / sum : 1;
        for (long j = lo < 0 ? 0 : lo; j <= hi && j < frames; j++) {
            double h = machine_weight_for(m, &kn, t - (double)j, scale, per) * g;
            acc[0] += h * data[j * ch];
            if (ch == 2) acc[1] += h * data[j * 2 + 1];
        }
    }
    *l = machine_word(m, (float)acc[0], k, 0, frames);
    *r = ch == 2 ? machine_word(m, (float)acc[1], k, 1, frames) : *l;
}

void reader_init(void); // builds the tables (once; any thread, before audio)

// A clock edge `ago` output samples (0 up to 1) before the output sample about to be read: the
// DAC goes to l (and r). ring[c][head .. head + READER_TAPS) is always inside the buffer (it is
// twice as long, and slid back as the head reaches the middle), so the sum is over plain runs.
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
        float *ring = rd->ring[c] + rd->head;
#ifdef __ARM_NEON
        float32x4_t vf = vdupq_n_f32(f), vd = vdupq_n_f32(d);
        for (int j = 0; j < READER_TAPS; j += 4) {
            float32x4_t wa = vld1q_f32(a + j), w = vmlaq_f32(wa, vsubq_f32(vld1q_f32(b + j), wa), vf);
            vst1q_f32(ring + j, vmlaq_f32(vld1q_f32(ring + j), w, vd));
        }
#else
        for (int j = 0; j < READER_TAPS; j++) ring[j] += d * (a[j] + f * (b[j] - a[j]));
#endif
    }
}

// The next output sample.
static inline void reader_out(struct reader *rd, float *l, float *r, int stereo) {
    int h = rd->head;
    *l = rd->held[0] + rd->ring[0][h];
    *r = stereo ? rd->held[1] + rd->ring[1][h] : *l;
    if (++h == READER_TAPS) { // the half read is done with: the half to come slides back
        for (int c = 0; c <= (stereo != 0); c++) {
            memcpy(rd->ring[c], rd->ring[c] + READER_TAPS, READER_TAPS * sizeof(float));
            memset(rd->ring[c] + READER_TAPS, 0, READER_TAPS * sizeof(float));
        }
        h = 0;
    }
    rd->head = h;
}

// The sum of n frames (ch channels, interleaved) each by its weight, the weights a line g of the
// way from row w0 to row w1: one machine sample's filter.
static inline void machine_dot(const float *x, int ch, const float *w0, const float *w1, float g, int n, float *l, float *r) {
    int i = 0;
    float a[2] = {0, 0}, b[2] = {0, 0};
#ifdef __ARM_NEON
    float32x4_t al = vdupq_n_f32(0), bl = al, ar = al, br = al;
    if (ch == 2) {
        for (; i + 4 <= n; i += 4) {
            float32x4x2_t d = vld2q_f32(x + i * 2);
            float32x4_t u = vld1q_f32(w0 + i), v = vld1q_f32(w1 + i);
            al = vmlaq_f32(al, u, d.val[0]), bl = vmlaq_f32(bl, v, d.val[0]);
            ar = vmlaq_f32(ar, u, d.val[1]), br = vmlaq_f32(br, v, d.val[1]);
        }
    } else {
        for (; i + 4 <= n; i += 4) {
            float32x4_t d = vld1q_f32(x + i);
            al = vmlaq_f32(al, vld1q_f32(w0 + i), d), bl = vmlaq_f32(bl, vld1q_f32(w1 + i), d);
        }
    }
    a[0] = vaddvq_f32(al), b[0] = vaddvq_f32(bl), a[1] = vaddvq_f32(ar), b[1] = vaddvq_f32(br);
#endif
    for (; i < n; i++)
        for (int c = 0; c < ch; c++) a[c] += w0[i] * x[i * ch + c], b[c] += w1[i] * x[i * ch + c];
    *l = a[0] + g * (b[0] - a[0]);
    *r = ch == 2 ? a[1] + g * (b[1] - a[1]) : *l;
}

#endif
