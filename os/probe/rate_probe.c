// What the MPC Sample's sound card accepts besides 44.1 kHz. Two modes:
//
//   rate-probe open OUTDIR   Asks the card for its ranges, then opens playback and capture
//                            together at each rate and period, plays silence for two seconds and
//                            measures the rate against the system clock. Makes no sound and
//                            changes no mixer setting.
//   rate-probe loop OUTDIR   The same, then, for a cable from the line output to the line input:
//                            at each rate that opened and each of the codec's four digital
//                            filters, plays a test signal at -20 dBFS (speaker off) and writes
//                            what came back to OUTDIR/loop_RATE_fN.wav, for analysis on a
//                            computer. Every control it changes is put back.
//
// The report goes to standard output.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>
#include "pcm.h"

static const int RATES[] = {22050, 24000, 32000, 44100, 48000};
static const int PERIODS[] = {32, 64, 128, 256};
#define N_RATES ((int)(sizeof RATES / sizeof RATES[0]))
#define N_PERIODS ((int)(sizeof PERIODS / sizeof PERIODS[0]))

// What the card says it allows, before anything is fixed and then with the format and rate fixed.
static void print_range(const char *what, struct snd_pcm_hw_params *hw, int param) {
    struct snd_interval *i = interval(hw, param);
    printf("    %-12s %u .. %u%s\n", what, i->min, i->max, i->empty ? " (empty)" : "");
}

static void refine(int card, int capture, int rate) {
    int fd = open_pcm(card, capture);
    if (fd < 0) {
        printf("  %s: open failed: %s\n", capture ? "capture" : "playback", strerror(errno));
        return;
    }
    struct snd_pcm_hw_params hw;
    hw_any(&hw);
    if (rate) {
        mask_only(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
        mask_only(&hw, SNDRV_PCM_HW_PARAM_FORMAT, (unsigned)SNDRV_PCM_FORMAT_S32_LE);
        interval_only(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
        interval_only(&hw, SNDRV_PCM_HW_PARAM_RATE, (unsigned)rate);
    }
    printf("  %s, %s:\n", capture ? "capture" : "playback", rate ? "S32_LE, 2 ch, rate fixed" : "nothing fixed");
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &hw) != 0) {
        printf("    refine failed: %s\n", strerror(errno));
    } else {
        if (!rate) {
            printf("    formats      0x%08x%08x\n", mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT)->bits[1], mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT)->bits[0]);
            print_range("channels", &hw, SNDRV_PCM_HW_PARAM_CHANNELS);
        }
        print_range("rate", &hw, SNDRV_PCM_HW_PARAM_RATE);
        print_range("period size", &hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE);
        print_range("periods", &hw, SNDRV_PCM_HW_PARAM_PERIODS);
        print_range("buffer size", &hw, SNDRV_PCM_HW_PARAM_BUFFER_SIZE);
    }
    close(fd);
}

// Plays `out` (stereo S32, or silence when null) and keeps what comes in (to `in`, when not
// null), a period at a time, input read before output written. Returns the rate measured
// against the system clock, with the number of stream errors in *errors.
static double run(int play, int cap, int period, long frames, const int32_t *out, int32_t *in, int *errors) {
    static int32_t zero[256 * 2], scratch[256 * 2];
    struct snd_xferi x;
    *errors = 0;
    for (int i = 0; i < 2; i++) { // two periods queued: the output starts
        x = (struct snd_xferi){.buf = zero, .frames = (snd_pcm_uframes_t)period};
        ioctl(play, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);
    }
    long done = 0, mark_at = -1;
    double mark = 0, last = 0;
    while (done + period <= frames) {
        x = (struct snd_xferi){.buf = in ? (void *)(in + done * 2) : (void *)scratch, .frames = (snd_pcm_uframes_t)period};
        int rc = ioctl(cap, SNDRV_PCM_IOCTL_READI_FRAMES, &x);
        last = now();
        if (rc != 0) {
            ++*errors;
            ioctl(cap, SNDRV_PCM_IOCTL_PREPARE);
            mark_at = -1; // the clock measurement starts again
        }
        x = (struct snd_xferi){.buf = out ? (void *)(out + done * 2) : (void *)zero, .frames = (snd_pcm_uframes_t)period};
        if (ioctl(play, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) != 0) {
            ++*errors;
            ioctl(play, SNDRV_PCM_IOCTL_PREPARE);
        }
        done += period;
        if (mark_at < 0 && rc == 0) mark_at = done, mark = last;
    }
    return mark_at >= 0 && last > mark ? (double)(done - mark_at) / (last - mark) : 0;
}

// The lines of the kernel's clock list that concern the audio clocks.
static void print_clocks(void) {
    FILE *f = fopen("/sys/kernel/debug/clk/clk_summary", "r");
    if (!f) {
        printf("      (clock list not readable)\n");
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f))
        if (strstr(line, "i2s1_8ch_tx") || strstr(line, "i2s1_mclkout_tx")) printf("      %s", line);
    fclose(f);
}

// ---- the loop-back signal ----
//
// 1.5 s silence (the output un-mutes), one sample at -12 dBFS (delay and filter response),
// 1 kHz and 5 kHz tones and a sweep from 20 Hz to 0.49 of the rate at -20 dBFS, then silence
// (the noise floor). Both channels alike.
#define TONE_LEVEL 0.1
#define CLICK_LEVEL 0.25

static long tone(double *x, long at, int rate, double hz, double seconds) {
    long n = (long)(seconds * rate), fade = rate / 200;
    for (long i = 0; i < n; i++) {
        double g = i < fade ? (double)i / fade : i >= n - fade ? (double)(n - 1 - i) / fade : 1.0;
        x[at + i] = TONE_LEVEL * g * sin(2 * M_PI * hz * i / rate);
    }
    return at + n;
}

static long make_signal(double **xp, int rate) {
    long total = (long)(11.5 * rate);
    double *x = calloc((size_t)total, sizeof *x);
    if (!x) return 0;
    long at = (long)(1.5 * rate);
    x[at] = CLICK_LEVEL;
    at += rate / 2;
    at = tone(x, at, rate, 1000, 1.0) + rate / 4;
    at = tone(x, at, rate, 5000, 1.0) + rate / 4;
    long n = 4L * rate, fade = rate / 200;
    double f0 = 20, f1 = 0.49 * rate, k = log(f1 / f0), T = 4.0;
    for (long i = 0; i < n; i++) { // phase of a sweep whose frequency rises as f0 * exp(k t / T)
        double t = (double)i / rate, ph = 2 * M_PI * f0 * T / k * (exp(k * t / T) - 1);
        double g = i < fade ? (double)i / fade : i >= n - fade ? (double)(n - 1 - i) / fade : 1.0;
        x[at + i] = TONE_LEVEL * g * sin(ph);
    }
    *xp = x;
    return total;
}

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v, p[1] = (unsigned char)(v >> 8), p[2] = (unsigned char)(v >> 16), p[3] = (unsigned char)(v >> 24);
}

static int save_wav(const char *path, const int32_t *data, long frames, int rate) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    unsigned char h[44] = "RIFF";
    uint32_t bytes = (uint32_t)frames * 8;
    put32(h + 4, 36 + bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    h[20] = 1, h[22] = 2; // PCM, two channels
    put32(h + 24, (uint32_t)rate);
    put32(h + 28, (uint32_t)rate * 8);
    h[32] = 8, h[34] = 32;
    memcpy(h + 36, "data", 4);
    put32(h + 40, bytes);
    int ok = fwrite(h, 1, 44, f) == 44 && fwrite(data, 8, (size_t)frames, f) == (size_t)frames;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static void loop_rate(int card, int rate, const char *dir) {
    static const char *const FILTER[4] = {"Sharp", "Short Delay Sharp", "Slow", "Short Delay Slow"};
    int period = 128;
    double *x = 0;
    long total = make_signal(&x, rate);
    total -= total % period;
    int32_t *out = malloc((size_t)total * 2 * sizeof *out), *in = malloc((size_t)total * 2 * sizeof *in);
    if (!total || !out || !in) {
        printf("  %d Hz: out of memory\n", rate);
        free(x), free(out), free(in);
        return;
    }
    for (long i = 0; i < total; i++) out[i * 2] = out[i * 2 + 1] = (int32_t)lrint(x[i] * 2147483647.0);
    free(x);
    for (int f = 0; f < 4; f++) {
        int play, cap, errors;
        char why[160], path[512];
        if (open_both(card, rate, period, &play, &cap, why, sizeof why) != 0) {
            printf("  %d Hz: %s\n", rate, why);
            break;
        }
        int set = ctl_set("Playback Digital Filter", f) == 0 && ctl_set("Capture Digital Filter", f) == 0;
        memset(in, 0, (size_t)total * 2 * sizeof *in);
        double measured = run(play, cap, period, total, out, in, &errors);
        close_both(play, cap);
        snprintf(path, sizeof path, "%s/loop_%d_f%d.wav", dir, rate, f);
        int saved = save_wav(path, in, total, rate);
        int32_t peak = 0;
        for (long i = 0; i < total * 2; i++) {
            int32_t a = in[i] < 0 ? (in[i] == INT32_MIN ? INT32_MAX : -in[i]) : in[i];
            if (a > peak) peak = a;
        }
        printf("  %d Hz, filter %d (%s): %s, %d stream errors, %.1f Hz by the clock, input peak %.1f dBFS, %s\n", rate, f, FILTER[f],
               set ? "set" : "FILTER NOT SET", errors, measured, peak > 0 ? 20 * log10(peak / 2147483648.0) : -200.0,
               saved == 0 ? "saved" : "NOT SAVED");
        fflush(stdout);
    }
    free(out), free(in);
}

int main(int argc, char **argv) {
    int loop = argc > 1 && strcmp(argv[1], "loop") == 0;
    const char *dir = argc > 2 ? argv[2] : ".";
    setvbuf(stdout, 0, _IOLBF, 0);
    printf("rate-probe (%s)\n", loop ? "loop-back" : "open only");
    int card = find_card();
    if (card < 0) {
        printf("no sound card at " SOUND_LINK "\n");
        return 1;
    }
    struct sched_param sp = {.sched_priority = 50};
    printf("card %d; real-time priority %s; /dev/i2c-2 %s\n", card, sched_setscheduler(0, SCHED_FIFO, &sp) == 0 ? "yes" : "no",
           access("/dev/i2c-2", F_OK) == 0 ? "present" : "absent");

    char path[32];
    snprintf(path, sizeof path, "/dev/snd/controlC%d", card);
    ctl = open(path, O_RDWR | O_CLOEXEC);
    static const char *const SHOWN[] = {"Playback Digital Filter", "Capture Digital Filter", "Capture HPF", "Playback Deemphasis",
                                        "Playback Volume", "Builtin Speaker Switch", "Builtin Microphone Switch", "TRS Switch",
                                        "Headphones Jack", "Line Out Jack"};
    printf("\n== controls as found\n");
    for (size_t i = 0; i < sizeof SHOWN / sizeof SHOWN[0]; i++) ctl_print(SHOWN[i]);

    printf("\n== memory\n");
    FILE *m = fopen("/proc/meminfo", "r");
    if (m) {
        char line[128];
        for (int i = 0; i < 3 && fgets(line, sizeof line, m); i++) printf("  %s", line);
        fclose(m);
    }

    printf("\n== what the card allows\n");
    for (int c = 0; c < 2; c++) {
        refine(card, c, 0);
        for (int r = 0; r < N_RATES; r++) {
            printf("  at %d Hz:\n", RATES[r]);
            refine(card, c, RATES[r]);
        }
    }

    printf("\n== opening playback and capture together (two seconds of silence each)\n");
    int opens[N_RATES] = {0};
    for (int r = 0; r < N_RATES; r++) {
        for (int p = 0; p < N_PERIODS; p++) {
            int play, cap, errors;
            char why[160];
            if (open_both(card, RATES[r], PERIODS[p], &play, &cap, why, sizeof why) != 0) {
                printf("  %5d Hz, period %3d: NO (%s)\n", RATES[r], PERIODS[p], why);
                continue;
            }
            long frames = 2L * RATES[r];
            double measured = run(play, cap, PERIODS[p], frames - frames % PERIODS[p], 0, 0, &errors);
            printf("  %5d Hz, period %3d: yes, %d stream errors, %.1f Hz by the clock (%+.0f ppm)\n", RATES[r], PERIODS[p], errors,
                   measured, measured > 0 ? (measured / RATES[r] - 1) * 1e6 : 0.0);
            if (PERIODS[p] == 128) print_clocks(), opens[r] = 1;
            close_both(play, cap);
            fflush(stdout);
        }
    }

    if (loop) {
        printf("\n== loop-back: line out to line in, test signal at -20 dBFS, speaker off\n");
        long dac = ctl_get("Playback Digital Filter"), adc = ctl_get("Capture Digital Filter");
        long speaker = ctl_get("Builtin Speaker Switch"), mic = ctl_get("Builtin Microphone Switch"), trs = ctl_get("TRS Switch");
        ctl_set("Builtin Speaker Switch", 0);
        ctl_set("Builtin Microphone Switch", 0);
        ctl_set("TRS Switch", 1);
        for (int r = 0; r < N_RATES; r++)
            if (opens[r]) loop_rate(card, RATES[r], dir);
        ctl_set("Playback Digital Filter", dac);
        ctl_set("Capture Digital Filter", adc);
        ctl_set("TRS Switch", trs);
        ctl_set("Builtin Microphone Switch", mic);
        ctl_set("Builtin Speaker Switch", speaker);
        printf("\n== controls as left\n");
        for (size_t i = 0; i < sizeof SHOWN / sizeof SHOWN[0]; i++) ctl_print(SHOWN[i]);
    }
    printf("\nRATE PROBE COMPLETE\n");
    return 0;
}
