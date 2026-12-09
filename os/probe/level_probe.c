// What the MPC Sample's knobs do to the audio, shown live: for a cable from the line output to
// the line input.
//
//   level-probe OUTDIR
//
// Plays a 1 kHz tone at -20 dBFS (speaker off) and shows the level coming back on each input,
// with the positions the panel reports for the main volume, K1-K3 and the slider, in guided
// steps (B3 or the wheel pushed: next; B1: back). Turn a knob: if the level follows, the knob is in
// the analog path; if only the reported number moves, it is read by the panel and applied by
// software. One step turns the tone off for the noise floor. STOP ends. Every change is written to OUTDIR/levels.txt. The controls it sets are put back.
#include "../lcd.h"
#include "../panel.h"
#include "pcm.h"
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

#define RATE 44100
#define PERIOD 128
#define TONE_HZ 1000.0
#define TONE_LEVEL 0.1 // -20 dBFS
#define WINDOW (RATE / 10)

static int play_fd = -1, cap_fd = -1;
static atomic_int stop_audio, tone_on = 1, stream_errors;
static _Atomic float rms_db[2] = {-200, -200}, peak_db[2] = {-200, -200};

static float to_db(double v) {
    return v > 1e-10 ? (float)(20 * log10(v)) : -200.0f;
}

static void *audio(void *arg) {
    (void)arg;
    struct sched_param sp = {.sched_priority = 50};
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    static int32_t out[PERIOD * 2], in[PERIOD * 2];
    struct snd_xferi x;
    for (int i = 0; i < 2; i++) { // two periods queued: the output starts
        x = (struct snd_xferi){.buf = out, .frames = PERIOD};
        ioctl(play_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);
    }
    double phase = 0, sum[2] = {0, 0}, peak[2] = {0, 0}, gain = 0;
    int n = 0;
    while (!atomic_load(&stop_audio)) {
        x = (struct snd_xferi){.buf = in, .frames = PERIOD};
        if (ioctl(cap_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) != 0) {
            atomic_fetch_add(&stream_errors, 1);
            ioctl(cap_fd, SNDRV_PCM_IOCTL_PREPARE);
        }
        for (int i = 0; i < PERIOD; i++) {
            for (int c = 0; c < 2; c++) {
                double v = in[i * 2 + c] / 2147483648.0, a = fabs(v);
                sum[c] += v * v;
                if (a > peak[c]) peak[c] = a;
            }
            if (++n == WINDOW) { // a sine's RMS shown as its peak level, so -20 dBFS reads -20
                for (int c = 0; c < 2; c++) {
                    atomic_store(&rms_db[c], to_db(sqrt(2 * sum[c] / n)));
                    atomic_store(&peak_db[c], to_db(peak[c]));
                    sum[c] = peak[c] = 0;
                }
                n = 0;
            }
        }
        double target = atomic_load(&tone_on) ? TONE_LEVEL : 0;
        for (int i = 0; i < PERIOD; i++) {
            gain += (target - gain) * 0.002; // on and off without a click
            int32_t v = (int32_t)lrint(gain * sin(phase) * 2147483647.0);
            out[i * 2] = out[i * 2 + 1] = v;
            phase += 2 * M_PI * TONE_HZ / RATE;
            if (phase > 2 * M_PI) phase -= 2 * M_PI;
        }
        x = (struct snd_xferi){.buf = out, .frames = PERIOD};
        if (ioctl(play_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) != 0) {
            atomic_fetch_add(&stream_errors, 1);
            ioctl(play_fd, SNDRV_PCM_IOCTL_PREPARE);
        }
    }
    return 0;
}

// The guided steps: B3 (or the wheel pushed) goes on, B1 back. Each step keeps the lowest and
// highest level seen, so a knob's whole travel shows as one figure.
static const struct {
    const char *title, *line1, *line2;
    int silent; // the tone is off for this step
} STEPS[] = {
    {"1 Cable", "Line out to line in.", "Phones unplugged. Wait.", 0},
    {"2 Main volume", "Turn fully down, then", "fully up, slowly.", 0},
    {"3 Input gain knob", "If there is one: fully", "down, then fully up.", 0},
    {"4 Other knobs", "K1 K2 K3 and the slider,", "each end to end.", 0},
    {"5 Noise floor", "Tone off. Touch nothing", "for five seconds.", 1},
    {"6 Done", "Press STOP. The MPC", "restarts by itself.", 0},
};
#define N_STEPS ((int)(sizeof STEPS / sizeof STEPS[0]))

struct state {
    FILE *log;
    double start;
    int main_at, knob[3], fader; // as the panel last reported them; -1 not yet
    int step;
    float lo[2], hi[2]; // this step: the levels' range
    int settle;         // frames to pass over after a step starts (the tone fading, the meter's window)
    float logged[2];
    int logged_ctl[5];
    const char *error;
};

// A level from -80 to 0 dBFS as a bar across the display.
static void bar(struct ui *u, int row, float db) {
    int w = UI_W - 2 * LCD_X - 8, x = LCD_X + 4, y = row * CELL_H + 3;
    float k = (db + 80) / 80;
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    lcd_box(u, x - 2, y - 2, w + 4, CELL_H - 2);
    lcd_fill(u, x, y, (int)(k * w), CELL_H - 6, LCD_FG);
}

static void step_summary(struct state *s) {
    if (!s->log || s->lo[0] > s->hi[0]) return;
    fprintf(s->log, "== step \"%s\": L %.1f .. %.1f dBFS (moved %.1f dB), R %.1f .. %.1f dBFS (moved %.1f dB)\n", STEPS[s->step].title,
            s->lo[0], s->hi[0], s->hi[0] - s->lo[0], s->lo[1], s->hi[1], s->hi[1] - s->lo[1]);
    fflush(s->log);
}

static void step_go(struct state *s, int to) {
    step_summary(s);
    s->step = to < 0 ? 0 : to >= N_STEPS ? N_STEPS - 1 : to;
    for (int c = 0; c < 2; c++) s->lo[c] = 1000, s->hi[c] = -1000;
    s->settle = 12; // 0.6 s
    atomic_store(&tone_on, !STEPS[s->step].silent);
    if (s->log) fprintf(s->log, "== step \"%s\" begins at %.2f s\n", STEPS[s->step].title, now() - s->start);
}

static int frame(struct ui *u, const struct input *in, void *arg) {
    struct state *s = arg;
    if (in->main_moved) s->main_at = in->main;
    for (int k = 0; k < 3; k++)
        if (in->knob_moved[k]) s->knob[k] = in->knob[k];
    if (in->fader_moved) s->fader = in->fader;
    if ((in->down & (1u << IN_B3)) || in->encoder_press) step_go(s, s->step + 1);
    if (in->down & (1u << IN_B1)) step_go(s, s->step - 1);

    float lv[2] = {atomic_load(&rms_db[0]), atomic_load(&rms_db[1])};
    int ctl_now[5] = {s->main_at, s->knob[0], s->knob[1], s->knob[2], s->fader};
    if (s->settle > 0) s->settle--;
    else
        for (int c = 0; c < 2; c++) {
            if (lv[c] < s->lo[c]) s->lo[c] = lv[c];
            if (lv[c] > s->hi[c]) s->hi[c] = lv[c];
        }
    float moved = s->hi[0] >= s->lo[0] ? s->hi[0] - s->lo[0] : 0;
    if (s->hi[1] >= s->lo[1] && s->hi[1] - s->lo[1] > moved) moved = s->hi[1] - s->lo[1];

    char line[64];
    ui_clear(u, LCD_BG);
    lcd_text(u, 0, KEY_ROW, "BACK              NEXT");
    lcd_rule(u, TITLE_ROW, STEPS[s->step].title);
    if (s->error) {
        lcd_text(u, 0, 4, s->error);
    } else {
        lcd_text(u, 0, 3, STEPS[s->step].line1);
        lcd_text(u, 0, 4, STEPS[s->step].line2);
        snprintf(line, sizeof line, "In L:%7.1f dBFS", lv[0]);
        lcd_text(u, 0, 6, line);
        bar(u, 7, lv[0]);
        snprintf(line, sizeof line, "In R:%7.1f dBFS", lv[1]);
        lcd_text(u, 0, 8, line);
        bar(u, 9, lv[1]);
        snprintf(line, sizeof line, "Main%4d  Slider%4d", s->main_at, s->fader);
        lcd_text(u, 0, 10, line);
        snprintf(line, sizeof line, "K1%4d  K2%4d  K3%4d", s->knob[0], s->knob[1], s->knob[2]);
        lcd_text(u, 0, 11, line);
        if (s->step == 0) {
            int ok = lv[0] > -40 && lv[1] > -40, hot = lv[0] > -3 || lv[1] > -3;
            lcd_text(u, 0, 13, hot ? "TOO LOUD: input clipping" : ok ? "Signal OK. Press NEXT." : "NO SIGNAL: check cable");
        } else if (STEPS[s->step].silent) {
            snprintf(line, sizeof line, "Floor L%6.1f R%6.1f", lv[0], lv[1]);
            lcd_text(u, 0, 13, line);
        } else if (s->step < N_STEPS - 1) {
            snprintf(line, sizeof line, "Level moved%5.1f dB", moved);
            lcd_text(u, 0, 12, line);
            lcd_text(u, 0, 13, moved > 1.0f ? "-> in the ANALOG path" : "-> no effect on audio");
        }
    }
    lcd_text(u, 0, BOTTOM_ROW, "STOP: end");

    int changed = fabsf(lv[0] - s->logged[0]) > 0.2f || fabsf(lv[1] - s->logged[1]) > 0.2f;
    for (int k = 0; k < 5; k++) changed |= ctl_now[k] != s->logged_ctl[k];
    if (s->log && changed) {
        fprintf(s->log, "%7.2f s  L %6.1f  R %6.1f dBFS  main %3d  K1 %3d  K2 %3d  K3 %3d  slider %3d\n", now() - s->start, lv[0], lv[1],
                ctl_now[0], ctl_now[1], ctl_now[2], ctl_now[3], ctl_now[4]);
        fflush(s->log);
        s->logged[0] = lv[0], s->logged[1] = lv[1];
        for (int k = 0; k < 5; k++) s->logged_ctl[k] = ctl_now[k];
    }
    ui_wake(u, 50);
    if (in->down & (1u << IN_STOP)) {
        step_summary(s);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    char path[512], why[160];
    static struct state s = {.main_at = -1, .knob = {-1, -1, -1}, .fader = -1, .logged = {-300, -300}, .lo = {1000, 1000}, .hi = {-1000, -1000}, .settle = 40};
    snprintf(path, sizeof path, "%s/levels.txt", dir);
    s.log = fopen(path, "w");
    s.start = now();
    lcd_set_scheme(SCREEN_MPC3000);

    int card = find_card();
    long speaker = -1, mic = -1, trs = -1;
    pthread_t thread;
    int running = 0;
    if (card < 0) {
        s.error = "No sound card";
    } else if (open_both(card, RATE, PERIOD, &play_fd, &cap_fd, why, sizeof why) != 0) {
        s.error = "Card did not open";
        if (s.log) fprintf(s.log, "open: %s\n", why);
    } else {
        snprintf(path, sizeof path, "/dev/snd/controlC%d", card);
        ctl = open(path, O_RDWR | O_CLOEXEC);
        speaker = ctl_get("Builtin Speaker Switch"), mic = ctl_get("Builtin Microphone Switch"), trs = ctl_get("TRS Switch");
        ctl_set("Builtin Speaker Switch", 0);
        ctl_set("Builtin Microphone Switch", 0);
        ctl_set("TRS Switch", 1);
        if (s.log)
            fprintf(s.log, "level-probe: 1 kHz at -20 dBFS, line in; codec Playback Volume %ld; filters DAC %ld ADC %ld\n",
                    ctl_get("Playback Volume"), ctl_get("Playback Digital Filter"), ctl_get("Capture Digital Filter"));
        running = pthread_create(&thread, 0, audio, 0) == 0;
    }
    int rc = panel_run(frame, &s);
    if (running) {
        atomic_store(&stop_audio, 1);
        pthread_join(thread, 0);
    }
    if (play_fd >= 0) close_both(play_fd, cap_fd);
    ctl_set("TRS Switch", trs);
    ctl_set("Builtin Microphone Switch", mic);
    ctl_set("Builtin Speaker Switch", speaker);
    if (s.log) {
        fprintf(s.log, "ended (panel_run %d), %d stream errors\n", rc, atomic_load(&stream_errors));
        fclose(s.log);
    }
    return 0;
}
