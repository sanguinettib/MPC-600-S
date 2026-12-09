#include "reader.h"

#include <math.h>
#include <pthread.h>

float reader_step[READER_PHASES + 1][READER_TAPS];

// Kaiser window, beta 8.9: about 90 dB down past the transition, which with 32 taps runs from
// 0.41 to 0.59 of the engine's rate (18 to 26 kHz at 44.1 kHz).
#define BETA 8.9
#define SUB 8 // integration steps in a phase

static double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

static double kernel(double t) { // a sinc cut off at half the engine's rate, windowed; t in output samples from its centre
    double w = t / READER_DELAY;
    if (w <= -1 || w >= 1) return 0;
    double win = bessel_i0(BETA * sqrt(1 - w * w)) / bessel_i0(BETA);
    double x = M_PI * t;
    return (fabs(x) < 1e-9 ? 1 : sin(x) / x) * win;
}

float machine_clean[2 * MACHINE_CROSSINGS * MACHINE_PER + 2];
float machine_analog[MACHINE_ANALOG_LEN * MACHINE_PER + 2];
float machine_analog_near[(MACHINE_ANALOG_LEN + 2 * MACHINE_NEAR_REACH) * MACHINE_PER + 2];

// CLEAN: a Kaiser sinc, 80 dB, its transition ending at half the lower rate: flat to 0.79 of it.
// ANALOG: eight poles, Butterworth, 3 dB down at 0.42 of the lower rate, as the anti-aliasing
// filters ahead of the old converters were in kind: it rings after an attack, and is not steep:
// 12 dB down at half the rate, 27 dB at 0.6 of it, so some of what is above folds back.
// Near: that, through a sinc that is flat to 0.42 of the rate and gone by 0.52.
#define CLEAN_BETA 7.86
#define CLEAN_CUT 0.894
#define ANALOG_FC 0.42
#define NEAR_CUT 0.47 // cycles a period, the middle of the sinc's transition
#define NEAR_STEP 8   // table points between the sinc's points in the sum

double machine_pre[MACHINE_PRE_TAPS];

// The raising's weights: (1 - A z) / (B0 + B1 z) as a series in z (one machine period), to a steady level of one.
static void build_emphasis(void) {
    double r = -MACHINE_DE_B1 / MACHINE_DE_B0, p = 1, sum = 0;
    for (int n = 0; n < MACHINE_PRE_TAPS; n++) {
        machine_pre[n] = (n ? p * r - MACHINE_DE_A * p : 1) / MACHINE_DE_B0;
        if (n) p *= r;
        sum += machine_pre[n];
    }
    for (int n = 0; n < MACHINE_PRE_TAPS; n++) machine_pre[n] /= sum;
}

float machine_interp_w[MACHINE_INTERP_PHASES][MACHINE_INTERP_TAPS];

// The six weights for each place between two samples (reader.h): sinc(x) through the window
// 0.43987 + 0.51048 cos(pi x / 3) + 0.05497 cos(2 pi x / 3) - 0.00532 cos(pi x), x the distance
// in samples (under 3); then whole numbers adding up to the unit, the odd ones out to the largest.
static void build_interp(void) {
    for (int p = 0; p < MACHINE_INTERP_PHASES; p++) {
        double w[MACHINE_INTERP_TAPS], sum = 0;
        for (int j = 0; j < MACHINE_INTERP_TAPS; j++) {
            double x = (double)(j - 2) - (double)p / MACHINE_INTERP_PHASES, a = M_PI * x;
            double win = fabs(x) >= 3 ? 0 : 0.43987 + 0.51048 * cos(a / 3) + 0.05497 * cos(2 * a / 3) - 0.00532 * cos(a);
            w[j] = (fabs(a) < 1e-9 ? 1 : sin(a) / a) * win, sum += w[j];
        }
        int big = 0, left = MACHINE_INTERP_UNIT;
        for (int j = 0; j < MACHINE_INTERP_TAPS; j++) {
            w[j] = floor(w[j] * MACHINE_INTERP_UNIT / sum + 0.5), left -= (int)w[j];
            if (w[j] > w[big]) big = j;
        }
        w[big] += left;
        for (int j = 0; j < MACHINE_INTERP_TAPS; j++) machine_interp_w[p][j] = (float)(w[j] / MACHINE_INTERP_UNIT);
    }
}

static void build_machine(void) {
    build_emphasis();
    build_interp();
    double i0b = bessel_i0(CLEAN_BETA);
    for (int i = 0; i <= 2 * MACHINE_CROSSINGS * MACHINE_PER; i++) {
        double t = (double)i / MACHINE_PER - MACHINE_CROSSINGS, w = t / MACHINE_CROSSINGS, x = M_PI * t * CLEAN_CUT;
        double win = fabs(w) >= 1 ? 0 : bessel_i0(CLEAN_BETA * sqrt(1 - w * w)) / i0b;
        machine_clean[i] = (float)((fabs(x) < 1e-9 ? 1 : sin(x) / x) * CLEAN_CUT * win);
    }
    // The analog filter's answer to an impulse, run finely enough (MACHINE_PER steps a period) to be the analog one.
    enum { N = MACHINE_ANALOG_LEN * MACHINE_PER, R = MACHINE_NEAR_REACH * MACHINE_PER };
    static double h[N + 1];
    double c[4][5], z[4][2] = {{0}};
    double k = tan(M_PI * ANALOG_FC / MACHINE_PER);
    for (int s = 0; s < 4; s++) {
        double q = 1 / (2 * cos(M_PI * (2 * s + 1) / 16)), norm = 1 / (1 + k / q + k * k);
        c[s][0] = k * k * norm, c[s][1] = 2 * c[s][0], c[s][2] = c[s][0];
        c[s][3] = 2 * (k * k - 1) * norm, c[s][4] = (1 - k / q + k * k) * norm;
    }
    double sum = 0;
    for (int i = 0; i <= N; i++) {
        double x = i == 0 ? 1 : 0;
        for (int s = 0; s < 4; s++) {
            double y = c[s][0] * x + z[s][0];
            z[s][0] = c[s][1] * x - c[s][3] * y + z[s][1];
            z[s][1] = c[s][2] * x - c[s][4] * y;
            x = y;
        }
        h[i] = x, sum += x;
    }
    for (int i = 0; i <= N; i++) h[i] *= MACHINE_PER / sum; // unity at DC
    for (int i = 0; i <= N; i++) machine_analog[i] = (float)h[i];
    // Near: h through the sinc, summed every NEAR_STEP table points (h is smooth at that scale).
    static double lp[2 * R / NEAR_STEP + 1];
    double lsum = 0;
    for (int m = 0; m <= 2 * R / NEAR_STEP; m++) {
        double t = (double)(m * NEAR_STEP - R) / MACHINE_PER, w = t / MACHINE_NEAR_REACH, x = 2 * M_PI * NEAR_CUT * t;
        double win = fabs(w) >= 1 ? 0 : bessel_i0(CLEAN_BETA * sqrt(1 - w * w)) / i0b;
        lp[m] = (fabs(x) < 1e-9 ? 1 : sin(x) / x) * win, lsum += lp[m];
    }
    for (int i = 0; i <= N + 2 * R; i++) { // the table's point i is the instant (i - R) table points after the impulse
        double acc = 0;
        for (int m = 0; m <= 2 * R / NEAR_STEP; m++) {
            int at = i - m * NEAR_STEP; // h's point: (i - R) - (m * NEAR_STEP - R)
            if (at >= 0 && at <= N) acc += h[at] * lp[m];
        }
        machine_analog_near[i] = (float)(acc / lsum);
    }
}

static void build(void) {
    build_machine();
    // The step is the kernel's running integral: 0 at the start, 1 after READER_TAPS samples.
    enum { N = READER_TAPS * READER_PHASES * SUB };
    static double sum[READER_TAPS * READER_PHASES + 1];
    double acc = 0, prev = kernel(-READER_DELAY);
    sum[0] = 0;
    for (int i = 1; i <= N; i++) {
        double k = kernel((double)i / (READER_PHASES * SUB) - READER_DELAY);
        acc += (prev + k) / 2;
        prev = k;
        if (i % SUB == 0) sum[i / SUB] = acc;
    }
    for (int p = 0; p <= READER_PHASES; p++)
        for (int j = 0; j < READER_TAPS; j++) reader_step[p][j] = (float)(sum[j * READER_PHASES + p] / acc - 1.0);
}

void reader_init(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, build);
}
