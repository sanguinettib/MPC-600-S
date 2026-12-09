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

static void build(void) {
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
