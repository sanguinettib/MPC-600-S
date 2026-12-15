// The MPC Sample's front panel: see panel.h.
//
// The display is a 320 x 240 SPI panel behind the kernel's DRM driver (/dev/dri/card0). We
// draw into our own buffer; rows that changed are copied into the driver's buffer and sent with
// a DIRTYFB. Sending ties up the SPI bus (a full screen takes about 50 ms), so it happens on a
// thread of its own and the OS never waits for it. The copy into the driver's buffer has to be
// made on that same thread: the cache maintenance in the ioctl only covers the calling CPU's
// writes, and pixels written from another thread can reach the panel as black.
//
// The panel's controls and lights are a MIDI port (the serial device the kernel names
// platform-fe670000.serial). It sends:
//   pads      channel 10 note on/off, and polyphonic pressure while held
//   buttons   channel 1 note on (velocity 127) and note off
//   controls  channel 1 CC: K1-K3 16-18, main volume 19, slider 20, the wheel 100
//             (1 a step clockwise, 127 a step back)
// and takes:
//   pads      SysEx F0 47 7F 5C 65 00 04 pad r g b F7, each colour 0..127
//   buttons   channel 1 CC, the button's note number: 0 off, 1 dim, 2 bright; the two-colour
//             ones take 3 x (first colour) + (second colour)
//   meters    channel 1 CC 83 (left) and 84 (right), five lights as bits
//   tracks    channel 1 CC 57-64, the lights A-H, 127 on
//   and channel 16 CC 0 and 1 at 127 power the meter and track lights, 0 turns them off.
#include "panel.h"
#include "rawmidi_plain.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

// ---- What the controls send ----

const unsigned char INPUT_PAD_NOTE[16] = {37, 36, 42, 82, 40, 38, 46, 44, 48, 47, 45, 43, 49, 55, 51, 53};

static const unsigned char BUTTON_NOTE[IN_N] = {
    [IN_PLAY] = 82,  [IN_STOP] = 81,         [IN_SEQ_REC] = 80,     [IN_SEQ] = 7,       [IN_SAMPLE] = 6,
    [IN_SAMPLE_REC] = 73, [IN_SAMPLE_SELECT] = 36, [IN_SHIFT] = 49, [IN_ERASE] = 9,     [IN_NOTE_REPEAT] = 11,
    [IN_TAP_TEMPO] = 53,  [IN_LEVELS] = 40,  [IN_LOOP] = 74,        [IN_CHOP] = 75,     [IN_MUTE] = 43,
    [IN_PAD_FX] = 1, [IN_KNOB_FX] = 0,       [IN_PAD_BANK] = 35,    [IN_B1] = 12,       [IN_B2] = 13,
    [IN_B3] = 14,    [IN_MINUS] = 55,        [IN_PLUS] = 54,        [IN_ENCODER] = 111,
};

// The buttons with a two-colour light.
static int two_colour(int button) {
    switch (button) {
    case IN_KNOB_FX: case IN_PAD_FX: case IN_SAMPLE: case IN_SEQ: case IN_ERASE: case IN_SAMPLE_SELECT:
    case IN_LEVELS: case IN_MUTE: case IN_TAP_TEMPO: case IN_LOOP: case IN_CHOP:
        return 1;
    default:
        return 0;
    }
}

static long long clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static long long clock_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

// When the message being handled came from the panel (microseconds; 0: now, as in the tests).
// The filters below time things by it, not by when the screen got to the message: a quick
// press and release read together after a long frame were held 0 ms, and taken for a glitch.
static long long msg_us;
static long long msg_now(void) {
    return msg_us ? msg_us / 1000 : clock_ms();
}

// ---- Input ----

int input_down(const struct input *in, int button) {
    return button >= 0 && button < IN_N && (in->down >> button) & 1;
}

#define CONFIRM_MAX_MS 4000 // a release this long after is not that press's (see the page buttons below)

// MUTE down, by a hand: its note-on came, and a pad was pressed since or it is not CONFIRM_MAX_MS
// old. (A lone note-on nobody pressed never gets its release: it stops counting then.)
static int mute_holding(const struct input_dev *dev, long long now) {
    if (!(dev->confirm_pending >> IN_MUTE & 1)) return 0;
    return dev->mute_used || now - dev->confirm_ms[IN_MUTE] <= CONFIRM_MAX_MS;
}

void input_begin(struct input *in, const struct input_dev *dev) {
    memset(in, 0, sizeof *in);
    for (int p = 0; p < 16; p++) in->pad_hit[p] = in->pad_pressure[p] = -1;
    if (!dev) return;
    in->held = dev->held;
    in->shift = (in->held >> IN_SHIFT) & 1;
    memcpy(in->pad_down, dev->pad_down, sizeof in->pad_down);
    in->mute_hold = mute_holding(dev, msg_now());
}

static int pad_threshold = 30; // presses lighter than this are noise (Pad Threshold in Settings)

void panel_set_pad_threshold(int velocity) {
    pad_threshold = velocity < 1 ? 1 : velocity > 60 ? 60 : velocity;
}

int panel_pad_threshold(void) {
    return pad_threshold;
}

#define CTL_GUARD_MS 400 // after a knob or slider movement
#define CTL_GUARD_VEL 80 // pad hits lighter than this are taken as the panel shaking
// A knob or the slider being turned shakes the panel: a press of the wheel, B1-B3 or -/+ within
// BUTTON_SHAKE_MS is that, not a hand.
//
// Not filtered (2.0I, from a 90 s capture of the panel's raw messages, Desktop "MPC Sample/
// akai-dump/panel-capture.txt"): the wheel turned hard back and forth for 45 s sent one pad
// message (velocity 11, under the threshold), and 189 pad presses sent no wheel step and no
// button message. The rules that dropped pads under 80 after a wheel step (28 real presses in
// the capture), wheel steps just after a pad (92 real steps) and buttons just after a pad were
// taken out.
#define BUTTON_SHAKE_MS 80

static void pad_message(struct input_dev *dev, struct input *in, int kind, int note, int value) {
    int p = 0;
    while (p < 16 && INPUT_PAD_NOTE[p] != note) p++;
    if (p == 16) return;
    if (kind == 0xA0) { // pressure on a held pad
        in->pad_pressure[p] = value;
        return;
    }
    if (kind == 0x90 && value > 0 && value < pad_threshold) { // too light: noise, or a brush
        if (dev) dev->light++;
        return;
    }
    // PAD BANK held: pads 1-8 jump to banks A-H, and play nothing; 9-16 do nothing.
    if (dev && kind == 0x90 && value > 0 && (dev->confirm_pending >> IN_PAD_BANK & 1)) {
        if (p < 8) in->bank_jump = p + 1, dev->bank_jumped = 1;
        dev->pad_eaten[p] = 1;
        return;
    }
    if (dev && dev->pad_eaten[p] && kind != 0x90 && kind != 0x80) return; // its pressure (not its release, 0x80: that is below)
    if (dev && dev->pad_eaten[p] && kind == 0x90 && value == 0) {
        dev->pad_eaten[p] = 0;
        return;
    }
    if (kind == 0x90 && value > 0) { // pressed
        long long now = msg_now();
        if (dev && dev->pad_down[p] && now - dev->pad_on_ms[p] < 100) { // sent again, still held
            dev->pad_bounces++;
            return;
        }
        // Auditioning while mixing uses the normal pad threshold. Keep the extra
        // vibration guard for shortcuts, wheel presses and other pages.
        int playing = dev && dev->play_during_adjust && !in->shift && !(in->held & (1u << IN_ERASE)) && !in->mute_hold;
        if (dev && value < CTL_GUARD_VEL &&
            ((!playing && dev->knob_ms && now - dev->knob_ms < CTL_GUARD_MS) || (dev->held >> IN_ENCODER & 1))) {
            dev->rejected++;
            return;
        }
        if (dev && mute_holding(dev, now)) dev->mute_used = 1; // held with MUTE: the OS takes it for the Track Mute page
        if (dev) dev->pad_on_vel[p] = value;
        if (dev) dev->pad_down[p] = 1, dev->pad_on_ms[p] = now, dev->pad_hit_ms = now;
        in->pad_hit[p] = value, in->pad_down[p] = 1;
        in->pad_us[p] = msg_us ? msg_us : clock_us();
    } else if (kind == 0x80 || (kind == 0x90 && value == 0)) {
        if (dev && dev->pad_eaten[p]) { // the release of a pad pressed for a bank jump
            dev->pad_eaten[p] = 0;
            return;
        }
        if (dev) dev->pad_down[p] = 0;
        in->pad_release[p] = 1, in->pad_down[p] = 0;
    }
}

// The panel's last raw bytes, and a note of them when KNOB FX is pressed: a tester saw Input
// Effects open by itself, so the log shows what arrived just before (panel_take_note).
// The raw bytes are kept by the reader thread, under the queue's lock (see the reader below).
static unsigned char raw_ring[48];
static unsigned raw_count;
static char raw_note[400];
static long long raw_start;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

static void raw_keep(unsigned char c) {
    raw_ring[raw_count++ % sizeof raw_ring] = c;
}

static void raw_snapshot(const char *what) {
    if (!raw_start) raw_start = clock_ms();
    int at = snprintf(raw_note, sizeof raw_note, "t=%llds %s; last bytes:", (clock_ms() - raw_start) / 1000, what);
    pthread_mutex_lock(&queue_lock);
    unsigned n = raw_count < sizeof raw_ring ? raw_count : (unsigned)sizeof raw_ring;
    for (unsigned i = raw_count - n; i != raw_count && at < (int)sizeof raw_note - 4; i++)
        at += snprintf(raw_note + at, sizeof raw_note - at, " %02x", raw_ring[i % sizeof raw_ring]);
    pthread_mutex_unlock(&queue_lock);
}

int panel_take_note(char *out, size_t n) {
    if (!raw_note[0]) return 0;
    snprintf(out, n, "%s", raw_note);
    raw_note[0] = 0;
    return 1;
}

// Buttons that only open a page (none of them is held for anything): they act on a whole
// press, note-on then note-off, so a stray message from the panel cannot open a page by itself.
// The others act at once: SHIFT, SAMPLE, ERASE, NOTE REPEAT, B1-B3 and -/+ are held with other
// controls, and PLAY, STOP, REC and TAP TEMPO keep time.
#define CONFIRM_BUTTONS ((1u << IN_KNOB_FX) | (1u << IN_PAD_FX) | (1u << IN_MUTE) | (1u << IN_LEVELS) | \
                         (1u << IN_LOOP) | (1u << IN_CHOP) | (1u << IN_SAMPLE_SELECT) | (1u << IN_SEQ) | \
                         (1u << IN_SAMPLE_REC) | (1u << IN_PAD_BANK))
#define CONFIRM_MIN_MS 12   // a finger holds a button longer than this; a glitch does not

static void button_message(struct input_dev *dev, struct input *in, int kind, int note, int value) {
    int b = 0;
    while (b < IN_N && BUTTON_NOTE[b] != note) b++;
    if (b == IN_N) return;
    unsigned bit = 1u << b;
    if (dev && b == IN_KNOB_FX && kind == 0x90) raw_snapshot(value == 127 ? "KNOB FX note-on" : "KNOB FX note");
    if (dev && (bit & CONFIRM_BUTTONS)) {
        long long now = msg_now();
        if (kind == 0x90 && value == 127) { // a press, maybe: kept until its release
            if (dev->confirm_pending & bit) dev->ghosts++; // the last one never released: not a press
            dev->confirm_pending |= bit;
            dev->confirm_ms[b] = now;
            if (b == IN_PAD_BANK) dev->bank_jumped = 0;
            if (b == IN_MUTE) dev->mute_used = 0, in->mute_hold = 1;
            if (in->shift) dev->confirm_shift |= bit;
            else dev->confirm_shift &= ~bit;
        } else if (kind == 0x80 || (kind == 0x90 && value == 0)) {
            if (!(dev->confirm_pending & bit)) return; // a release with no press: nothing
            dev->confirm_pending &= ~bit;
            if (b == IN_PAD_BANK && dev->bank_jumped) { // it was held for a jump: no step on top of it
                dev->bank_jumped = 0;
                return;
            }
            if (b == IN_MUTE) { // (a pad pressed in this same frame is still the page's)
                int hit = 0;
                for (int p = 0; p < 16; p++) hit |= in->pad_hit[p] >= 0;
                if (!hit) in->mute_hold = 0;
            }
            if (b == IN_MUTE && dev->mute_used) { // it was held for pads: not a press of its own
                dev->mute_used = 0;
                return;
            }
            long long held = now - dev->confirm_ms[b];
            if (held < CONFIRM_MIN_MS || held > CONFIRM_MAX_MS) {
                dev->ghosts++;
                if (b == IN_KNOB_FX) raw_snapshot("KNOB FX ignored (not a whole press)");
                return;
            }
            // The whole press, now: down this frame, let go the next, with SHIFT as it was when
            // the button went down.
            in->down |= bit, in->held |= bit;
            dev->late_up |= bit;
            if (dev->confirm_shift & bit) in->held |= 1u << IN_SHIFT;
            in->shift = (in->held >> IN_SHIFT) & 1;
            if (b == IN_KNOB_FX) raw_snapshot("KNOB FX pressed");
        }
        return;
    }
    if (kind == 0x90 && value == 127) { // a press (other velocities are not the panel's presses)
        // The cursor's and the page's buttons, just after a knob or the slider moved: the panel shaking.
        unsigned shaken = (1u << IN_ENCODER) | (1u << IN_B1) | (1u << IN_B2) | (1u << IN_B3) | (1u << IN_MINUS) | (1u << IN_PLUS);
        long long t = msg_now();
        int after_knob = dev && dev->knob_ms && t - dev->knob_ms < BUTTON_SHAKE_MS;
        if (dev && (bit & shaken) && !(dev->held & bit) && after_knob) {
            dev->ghosts++;
            return; // and its release, with no press before it, is nothing either
        }
        if (!(in->held & bit)) {
            in->down |= bit;
            if (b == IN_ENCODER) in->encoder_press = 1;
        }
        if (b == IN_ENCODER && dev) dev->ctl_ms = msg_now();
        in->held |= bit;
        if (dev) dev->held |= bit, dev->confirm_ms[b] = msg_now();
    } else if (kind == 0x80 || (kind == 0x90 && value == 0)) {
        // A release with no press before it is a stray message, not a release: ERASE, for one,
        // acts on its release, and a lone one opened the Erase page.
        if (dev && !(dev->held & bit) && !(in->held & bit)) {
            dev->ghosts++;
            return;
        }
        // ERASE's tap acts on the release: shorter than a finger's press, it was not one.
        if (dev && b == IN_ERASE && msg_now() - dev->confirm_ms[b] < CONFIRM_MIN_MS) {
            dev->ghosts++;
            dev->held &= ~bit, in->held &= ~bit, in->down &= ~bit;
            dev->late_up &= ~bit;
            in->shift = (in->held >> IN_SHIFT) & 1;
            return;
        }
        if ((in->down & bit) && dev) { // pressed this same frame: a quick tap, released next frame
            dev->late_up |= bit;
        } else {
            in->held &= ~bit;
            if (dev) dev->held &= ~bit;
            in->up |= bit;
        }
    }
    in->shift = (in->held >> IN_SHIFT) & 1;
}

int input_late_releases(struct input_dev *dev, struct input *in) {
    unsigned bits = dev->late_up;
    if (!bits) return 0;
    dev->late_up = 0;
    dev->held &= ~bits;
    in->held &= ~bits;
    in->up |= bits;
    in->shift = (in->held >> IN_SHIFT) & 1;
    return 1;
}

// A knob, the slider or the main volume: taken if near the last value, or once readings confirm one
// held back. A reading far from the last is held back: alone, it was noise. The main volume needs two
// confirming readings, not one: a dropout to 0 sent twice in a row would otherwise silence the output
// until the knob is touched again. A real turn passes through the values in between.
#define CTL_JUMP 16
// The main volume, more so: a jump far from where it is must hold for MAIN_HOLD_MS, over at least
// three more readings, before it is taken. A real turn, however quick, comes in small steps (each
// taken at once); a stray reading repeated (0, 0, 0) silenced the MPC until the knob was touched.
#define MAIN_HOLD_MS 100
#define TURN_MS 150 // a move taken this recently: the control is still turning
static int control_value(struct input_dev *dev, int c, int value) {
    if (!dev) return value;
    int need = c == 3 ? 3 : 1;
    long long now = msg_now();
    if (!dev->ctl_known[c] || abs(value - dev->ctl_last[c]) <= CTL_JUMP) {
        dev->ctl_known[c] = 1, dev->ctl_last[c] = value, dev->ctl_held[c] = -1, dev->ctl_confirms[c] = 0;
        return value;
    }
    // A fast turn: the jump goes the way the control is already turning (a move taken just now), or
    // on past the reading held back from where it was (90, 60, 30). Taken at once: a quick turn to
    // the end of its travel ends there, with no reading after to confirm it. A stray comes at rest.
    int way = value > dev->ctl_last[c] ? 1 : -1;
    int turning = dev->ctl_dir[c] == way && now - dev->ctl_move_ms[c] <= TURN_MS;
    int onward = dev->ctl_held[c] >= 0 && (dev->ctl_held[c] - dev->ctl_last[c]) * way > 0 && (value - dev->ctl_held[c]) * way > 6;
    if (c == 3 && (turning || onward)) { // the main volume (the knobs: a stray matters more there)
        dev->ctl_last[c] = value, dev->ctl_held[c] = -1, dev->ctl_confirms[c] = 0;
        return value;
    }
    if (dev->ctl_held[c] >= 0 && abs(value - dev->ctl_held[c]) <= 6) {
        if (++dev->ctl_confirms[c] >= need && (c != 3 || now - dev->ctl_held_ms[c] >= MAIN_HOLD_MS)) {
            if (c == 3) { // for the log: a jump of the main volume taken, and from where
                if (!raw_start) raw_start = now;
                snprintf(raw_note, sizeof raw_note, "t=%llds MAIN volume jump %d -> %d taken (held %lld ms, %d readings)",
                         (now - raw_start) / 1000, dev->ctl_last[c], value, now - dev->ctl_held_ms[c], dev->ctl_confirms[c] + 1);
            }
            dev->ctl_last[c] = value, dev->ctl_held[c] = -1, dev->ctl_confirms[c] = 0;
            return value;
        }
        dev->ctl_held[c] = value;
        return -1;
    }
    if (dev->ctl_held[c] >= 0) dev->rejected++; // the one held back was not confirmed
    dev->ctl_held[c] = value, dev->ctl_confirms[c] = 0, dev->ctl_held_ms[c] = now;
    return -1;
}

// A control at rest is not a turn. See input_dev's ctl_out: the value passed on, or -1.
#define CTL_DEAD 2
#define CTL_REST_MS 400
static unsigned flicker_count;
unsigned panel_flicker(void) {
    return flicker_count;
}
static int settle(struct input_dev *dev, int c, int value) {
    long long now = msg_now();
    if (!dev->ctl_out_known[c]) { // the first reading: where it is, not a move
        dev->ctl_out_known[c] = 1, dev->ctl_out[c] = value, dev->ctl_dir[c] = 0;
        return c == 3 ? value : -1; // but the main volume is set from it: it may be all the way down
    }
    if (dev->ctl_dir[c] && now - dev->ctl_move_ms[c] > CTL_REST_MS) dev->ctl_dir[c] = 0; // at rest again
    int d = value - dev->ctl_out[c];
    if (!d) return -1;
    int on = (dev->ctl_dir[c] > 0 && d > 0) || (dev->ctl_dir[c] < 0 && d < 0); // a turn going on
    if (!on && abs(d) < CTL_DEAD) {
        flicker_count++, dev->flicker++;
        return -1;
    }
    dev->ctl_dir[c] = d > 0 ? 1 : -1, dev->ctl_out[c] = value, dev->ctl_move_ms[c] = now;
    return value;
}

static void control_message(struct input_dev *dev, struct input *in, int cc, int value) {
    if (dev && (cc == 100)) dev->ctl_ms = msg_now(); // the wheel being worked (knobs: once a move is taken, below)
    if (cc == 100) {
        int step = value < 64 ? value : value - 128; // two's complement steps (a fast turn sends 2, 3, -2, -3)
        if (dev) dev->wheel_ms = msg_now();
        in->encoder += step;
        return;
    }
    int c = cc >= 16 && cc <= 18 ? cc - 16 : cc == 19 ? 3 : cc == 20 ? 4 : -1;
    if (c < 0 || (value = control_value(dev, c, value)) < 0) return;
    if (dev && (value = settle(dev, c, value)) < 0) return;
    if (dev) dev->ctl_ms = msg_now(); // a control being worked: pads close to it shake
    if (dev && c != 3) dev->knob_ms = dev->ctl_ms;
    if (c < 3) in->knob_moved[c] = 1, in->knob[c] = value;
    else if (c == 3) in->main_moved = 1, in->main = value;
    else in->fader_moved = 1, in->fader = value;
}

void input_push(struct input_dev *dev, struct input *in, const unsigned char m[3]) {
    int kind = m[0] & 0xF0, channel = m[0] & 0x0F, d1 = m[1] & 0x7F, d2 = m[2] & 0x7F;
    if (channel == 9 && (kind == 0x90 || kind == 0x80 || kind == 0xA0)) pad_message(dev, in, kind, d1, d2);
    else if (channel == 0 && (kind == 0x90 || kind == 0x80)) button_message(dev, in, kind, d1, d2);
    else if (channel == 0 && kind == 0xB0) control_message(dev, in, d1, d2);
}

// MIDI bytes into whole messages: running status kept, SysEx and real-time bytes passed over.
struct reader {
    unsigned char status, data[2];
    int have, sysex, running; // running: the status is carried over from the last message
};

static int reader_byte(struct reader *r, unsigned char c, unsigned char out[3]) {
    if (c >= 0xF8) return 0; // real time: passes through anything
    if (c == 0xF0) {
        r->sysex = 1, r->status = 0;
        return 0;
    }
    if (c >= 0xF1) { // the end of SysEx, or a system common message: neither is ours
        r->sysex = 0, r->status = 0;
        return 0;
    }
    if (c & 0x80) {
        r->sysex = 0, r->status = c, r->have = 0, r->running = 0;
        return 0;
    }
    if (r->sysex || !r->status) return 0;
    r->data[r->have++] = c;
    int need = (r->status & 0xE0) == 0xC0 ? 1 : 2; // program change and channel pressure: one byte
    if (r->have < need) return 0;
    int was_running = r->running;
    r->have = 0, r->running = 1; // running status: the next data bytes are another of the same
    // The panel pads its packets with zeros after each message, and gives every real message its
    // own status byte. Zeros under running status are that padding: after a note, they read as
    // note 0 (KNOB FX) at velocity 0, a release a moment after every press, so KNOB FX never
    // made a whole press (and opened Input Effects by itself before page buttons waited for one).
    if (was_running && !r->data[0] && (need == 1 || !r->data[1])) return 0;
    out[0] = r->status, out[1] = r->data[0], out[2] = need == 2 ? r->data[1] : 0;
    return 1;
}

// For the tests: bytes as they come from the panel, into messages (a reader kept between calls).
int panel_parse(const unsigned char *b, int n, unsigned char out[][3], int max) {
    static struct reader r;
    int k = 0;
    for (int i = 0; i < n && k < max; i++)
        if (reader_byte(&r, b[i], out[k])) k++;
    return k;
}

// ---- Drawing ----

void ui_wake(struct ui *u, int ms) {
    if (ms < 1) ms = 1;
    if (!u->wake_ms || ms < u->wake_ms) u->wake_ms = ms;
}

static void display_frame(const uint32_t *frame);

void ui_present(struct ui *u) {
    display_frame(u->px);
}

void ui_quit(struct ui *u) {
    u->quit = 1;
}

void ui_clear(struct ui *u, uint32_t color) {
    for (int i = 0; i < UI_W * UI_H; i++) u->px[i] = color;
}

void ui_led(struct ui *u, int pad, int r, int g, int b) {
    if (pad < 0 || pad >= 16 || u->nled >= 16) return;
    u->led[u->nled].index = (unsigned char)pad;
    u->led[u->nled].r = (unsigned char)(r < 0 ? 0 : r > 127 ? 127 : r);
    u->led[u->nled].g = (unsigned char)(g < 0 ? 0 : g > 127 ? 127 : g);
    u->led[u->nled].b = (unsigned char)(b < 0 ? 0 : b > 127 ? 127 : b);
    u->nled++;
}

void ui_button_led(struct ui *u, int button, int level) {
    if (button < 0 || button >= IN_N) return;
    u->button_mask |= 1u << button;
    u->button_level[button] = (unsigned char)(level < 0 ? 0 : level > 2 ? 2 : level);
}

void ui_meter(struct ui *u, int left, int right) {
    u->meter_left = left & 0x1F, u->meter_right = right & 0x1F;
}

// ---- The display ----

static struct {
    int fd, ok;
    uint32_t *mem; // the driver's buffer
    int pitch;     // its row length, in pixels
    unsigned fb, size;
    // Shared with the sending thread, under lock: the newest frame, and the rows not yet sent.
    pthread_mutex_t lock;
    pthread_cond_t wake;
    uint32_t shown[UI_W * UI_H];
    int top, bottom; // rows top..bottom-1 to send; top >= bottom: none
    int stop, running;
    pthread_t thread;
} disp = {.fd = -1, .lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static int ioctl_retry(int fd, unsigned long request, void *arg) {
    int r;
    do r = ioctl(fd, request, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

static void display_close(void) {
    if (disp.running) {
        pthread_mutex_lock(&disp.lock);
        disp.stop = 1;
        pthread_cond_signal(&disp.wake);
        pthread_mutex_unlock(&disp.lock);
        pthread_join(disp.thread, 0);
        disp.running = 0;
    }
    if (disp.mem) { // dark, so the stock app takes over a clean screen
        memset(disp.mem, 0, disp.size);
        struct drm_clip_rect all = {0, 0, UI_W, UI_H};
        struct drm_mode_fb_dirty_cmd dirty = {.fb_id = disp.fb, .num_clips = 1, .clips_ptr = (uintptr_t)&all};
        ioctl_retry(disp.fd, DRM_IOCTL_MODE_DIRTYFB, &dirty);
        munmap(disp.mem, disp.size);
        disp.mem = 0;
    }
    if (disp.fd >= 0) {
        ioctl(disp.fd, DRM_IOCTL_DROP_MASTER, 0);
        close(disp.fd);
        disp.fd = -1;
    }
    disp.ok = 0;
}

static void *display_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&disp.lock);
    for (;;) {
        while (!disp.stop && disp.top >= disp.bottom) pthread_cond_wait(&disp.wake, &disp.lock);
        if (disp.stop) break;
        int top = disp.top, bottom = disp.bottom;
        for (int y = top; y < bottom; y++) memcpy(disp.mem + y * disp.pitch, disp.shown + y * UI_W, UI_W * 4);
        disp.top = UI_H, disp.bottom = 0;
        pthread_mutex_unlock(&disp.lock); // the OS draws on while these rows go out
        struct drm_clip_rect band = {0, (unsigned short)top, UI_W, (unsigned short)bottom};
        struct drm_mode_fb_dirty_cmd dirty = {.fb_id = disp.fb, .num_clips = 1, .clips_ptr = (uintptr_t)&band};
        ioctl_retry(disp.fd, DRM_IOCTL_MODE_DIRTYFB, &dirty);
        pthread_mutex_lock(&disp.lock);
    }
    pthread_mutex_unlock(&disp.lock);
    return 0;
}

static int display_open(void) {
    disp.fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (disp.fd < 0) return -1;
    // The stock app may still hold the display for a moment: wait for it, up to a second.
    int master = 0;
    for (int i = 0; i < 50 && !master; i++) {
        master = ioctl(disp.fd, DRM_IOCTL_SET_MASTER, 0) == 0;
        if (!master && errno != EBUSY) break;
        if (!master) usleep(20000);
    }
    uint32_t crtc[4], conn[4];
    struct drm_mode_card_res res = {.crtc_id_ptr = (uintptr_t)crtc, .connector_id_ptr = (uintptr_t)conn, .count_crtcs = 4,
                                    .count_connectors = 4};
    struct drm_mode_modeinfo modes[8];
    struct drm_mode_get_connector c = {0};
    if (!master || ioctl_retry(disp.fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 || !res.count_crtcs || !res.count_connectors) goto fail;
    c.connector_id = conn[0];
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0 || c.count_modes < 1 || c.count_modes > 8) goto fail;
    unsigned nmodes = c.count_modes;
    memset(&c, 0, sizeof c);
    c.connector_id = conn[0], c.count_modes = nmodes, c.modes_ptr = (uintptr_t)modes;
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0) goto fail;
    int m = -1;
    for (unsigned i = 0; i < nmodes && m < 0; i++)
        if (modes[i].hdisplay == UI_W && modes[i].vdisplay == UI_H) m = (int)i;
    if (m < 0) goto fail;
    struct drm_mode_create_dumb dumb = {.width = UI_W, .height = UI_H, .bpp = 32};
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) < 0) goto fail;
    struct drm_mode_fb_cmd2 fb = {.width = UI_W, .height = UI_H, .pixel_format = DRM_FORMAT_XRGB8888, .handles = {dumb.handle},
                                  .pitches = {dumb.pitch}};
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) goto fail;
    struct drm_mode_map_dumb map = {.handle = dumb.handle};
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0) goto fail;
    void *mem = mmap(0, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, disp.fd, (off_t)map.offset);
    if (mem == MAP_FAILED) goto fail;
    disp.mem = mem, disp.size = (unsigned)dumb.size, disp.pitch = (int)(dumb.pitch / 4), disp.fb = fb.fb_id;
    memset(disp.mem, 0, disp.size);
    struct drm_mode_crtc set = {.crtc_id = crtc[0], .fb_id = fb.fb_id, .set_connectors_ptr = (uintptr_t)&conn[0],
                                .count_connectors = 1, .mode = modes[m], .mode_valid = 1};
    if (ioctl_retry(disp.fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) goto fail;
    memset(disp.shown, 0, sizeof disp.shown);
    disp.top = UI_H, disp.bottom = 0, disp.stop = 0;
    disp.ok = 1;
    disp.running = pthread_create(&disp.thread, 0, display_thread, 0) == 0;
    return 0;
fail:
    display_close();
    return -1;
}

// The rows of the frame that differ from what is shown, handed to the sending thread.
static void display_frame(const uint32_t *frame) {
    if (!disp.ok) return;
    pthread_mutex_lock(&disp.lock);
    int top = UI_H, bottom = 0;
    for (int y = 0; y < UI_H; y++) {
        const uint32_t *row = frame + y * UI_W;
        uint32_t *was = disp.shown + y * UI_W;
        if (memcmp(row, was, UI_W * 4) == 0) continue;
        memcpy(was, row, UI_W * 4);
        if (y < top) top = y;
        bottom = y + 1;
    }
    if (top < bottom) {
        if (top < disp.top) disp.top = top;
        if (bottom > disp.bottom) disp.bottom = bottom;
        pthread_cond_signal(&disp.wake);
    }
    pthread_mutex_unlock(&disp.lock);
}

// ---- The panel's port and its lights ----

static struct {
    int fd;
    int style; // two-colour buttons: 0 both colours, 1 the first, 2 the second
    unsigned char pad[16][3];
    int pad_known[16];
    unsigned char button[IN_N];
    int button_known[IN_N];
    int left, right, track, powered;
    int plain; // rawmidi_plain's answer when the port opened (0: plain bytes)
} port = {.fd = -1};

void panel_set_bicolour_style(int style) {
    port.style = style;
    memset(port.button_known, 0, sizeof port.button_known); // sent again in the new style
}

static void port_send(const unsigned char *b, int n) {
    while (port.fd >= 0 && n > 0) {
        ssize_t w = write(port.fd, b, (size_t)n);
        if (w > 0) {
            b += w, n -= (int)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
            usleep(200); // the port is full for a moment
        } else {
            return;
        }
    }
}

static void port_cc(int channel, int cc, int value) {
    unsigned char m[3] = {(unsigned char)(0xB0 | channel), (unsigned char)cc, (unsigned char)value};
    port_send(m, 3);
}

static int port_open(void) {
    char link[128];
    ssize_t n = readlink("/dev/snd/by-path/platform-fe670000.serial", link, sizeof link - 1);
    if (n <= 0) return -1;
    link[n] = 0;
    const char *c = strstr(link, "controlC");
    if (!c) return -1;
    char path[40];
    snprintf(path, sizeof path, "/dev/snd/midiC%dD0", atoi(c + 8));
    port.fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (port.fd < 0) return -1;
    port.plain = rawmidi_plain(port.fd); // see rawmidi_plain.h: the stock app may have left it framed
    snprintf(raw_note, sizeof raw_note, "panel port: %s", port.plain ? "FRAMING NOT SET (kernel refused)" : "plain bytes (framing off)");
    return 0;
}

static void lights_power(int on) {
    if (on == port.powered) return;
    port_cc(15, 0, on ? 127 : 0);
    port_cc(15, 1, on ? 127 : 0);
    port.powered = on;
}

static void lights(const struct ui *u) {
    for (int i = 0; i < u->nled; i++) {
        int p = u->led[i].index;
        unsigned char rgb[3] = {u->led[i].r, u->led[i].g, u->led[i].b};
        if (port.pad_known[p] && !memcmp(port.pad[p], rgb, 3)) continue;
        unsigned char m[12] = {0xF0, 0x47, 0x7F, 0x5C, 0x65, 0x00, 0x04, (unsigned char)p, rgb[0], rgb[1], rgb[2], 0xF7};
        port_send(m, 12);
        memcpy(port.pad[p], rgb, 3), port.pad_known[p] = 1;
    }
    for (int b = 0; b < IN_N; b++) {
        if (!(u->button_mask >> b & 1)) continue;
        int level = u->button_level[b], value = level;
        if (two_colour(b) && level) value = port.style == 1 ? 3 * level : port.style == 2 ? level : 4 * level;
        if (port.button_known[b] && port.button[b] == value) continue;
        port_cc(0, BUTTON_NOTE[b], value);
        port.button[b] = (unsigned char)value, port.button_known[b] = 1;
    }
    int track = u->track_led >= 0 && u->track_led < 8 ? u->track_led : -1;
    if (u->meter_left || u->meter_right || track >= 0) lights_power(1);
    if (u->meter_left != port.left) port_cc(0, 83, u->meter_left), port.left = u->meter_left;
    if (u->meter_right != port.right) port_cc(0, 84, u->meter_right), port.right = u->meter_right;
    if (track != port.track) {
        if (port.track >= 0) port_cc(0, 57 + port.track, 0);
        if (track >= 0) port_cc(0, 57 + track, 127);
        port.track = track;
    }
    if (!u->meter_left && !u->meter_right && track < 0) lights_power(0);
}

static void lights_off(void) {
    struct ui dark = {.track_led = -1, .nled = 16, .button_mask = (1u << IN_N) - 1};
    for (int p = 0; p < 16; p++) dark.led[p].index = (unsigned char)p;
    lights(&dark);
    lights_power(0);
}

// ---- The backlight ----
//
// The kernel's backlight device (a PWM, in a few steps: /sys/class/backlight/NAME/brightness,
// 0 to max_brightness). Level 1..PANEL_BACKLIGHT_LEVELS is spread over its steps from 1 up, so
// the display never goes fully dark from here.
static struct {
    char dir[96];
    int found, max, original, wanted; // found: 0 not looked for yet, 1 there, -1 none
} backlight;

static int backlight_read(const char *file) {
    char path[160];
    snprintf(path, sizeof path, "%s/%s", backlight.dir, file);
    FILE *f = fopen(path, "r");
    int v = -1;
    if (f) {
        if (fscanf(f, "%d", &v) != 1) v = -1;
        fclose(f);
    }
    return v;
}

static void backlight_write(int value) {
    char path[160];
    snprintf(path, sizeof path, "%s/brightness", backlight.dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%d\n", value);
    fclose(f);
}

static int backlight_find(void) {
    if (backlight.found) return backlight.found > 0;
    backlight.found = -1;
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && backlight.found < 0) {
        if (e->d_name[0] == '.') continue;
        snprintf(backlight.dir, sizeof backlight.dir, "/sys/class/backlight/%.60s", e->d_name);
        backlight.max = backlight_read("max_brightness");
        backlight.original = backlight_read("brightness");
        if (backlight.max >= 1 && backlight.original >= 0) backlight.found = 1;
    }
    closedir(d);
    return backlight.found > 0;
}

int panel_backlight_step(int level, int max) {
    level = level < 1 ? 1 : level > PANEL_BACKLIGHT_LEVELS ? PANEL_BACKLIGHT_LEVELS : level;
    if (max <= 1) return 1;
    // level 1 is step 1, the top level the top step, the others evenly between
    return 1 + ((level - 1) * (max - 1) + (PANEL_BACKLIGHT_LEVELS - 1) / 2) / (PANEL_BACKLIGHT_LEVELS - 1);
}

void panel_set_backlight(int level) {
    backlight.wanted = level;
    if (backlight_find()) backlight_write(panel_backlight_step(level, backlight.max));
}

static void backlight_restore(void) {
    if (backlight.found > 0 && backlight.wanted) backlight_write(backlight.original);
}

// ---- The frame loop ----

static struct input_dev *running_dev;
static int (*extra_fds)(int *out, int max);

void panel_set_extra_fds(int (*fds)(int *out, int max)) {
    extra_fds = fds;
}

unsigned panel_pad_bounces(void) {
    return running_dev ? running_dev->pad_bounces : 0;
}

unsigned panel_rejected(void) {
    return running_dev ? running_dev->rejected : 0;
}

unsigned panel_light(void) {
    return running_dev ? running_dev->light : 0;
}

// ---- The panel's reader ----
//
// A thread of its own reads the panel the moment a message comes and notes the time. The
// screen took the messages only between frames before: a hit that came while a frame was
// being made waited for it, and was played and recorded that much late. Now the time it came
// goes with it (msg_us), and a recording puts the hit where it was played (pad_late_us).

#define QUEUE_N 2048
static struct {
    struct {
        unsigned char m[3];
        long long us;
    } q[QUEUE_N];
    unsigned head, tail; // under queue_lock
    unsigned lost;       // messages that found the queue full
    int wake[2];         // a byte in the pipe: messages waiting
    int stop, running;
    pthread_t thread;
} rq = {.wake = {-1, -1}};

static void *reader_thread(void *arg) {
    (void)arg;
    struct reader rd = {0};
    for (;;) {
        pthread_mutex_lock(&queue_lock);
        int stop = rq.stop;
        pthread_mutex_unlock(&queue_lock);
        if (stop) break;
        struct pollfd p = {.fd = port.fd, .events = POLLIN};
        if (poll(&p, 1, 100) <= 0 || !(p.revents & POLLIN)) continue;
        unsigned char buf[256], msg[3];
        ssize_t n;
        int any = 0;
        while ((n = read(port.fd, buf, sizeof buf)) > 0) {
            long long us = clock_us();
            pthread_mutex_lock(&queue_lock);
            for (ssize_t i = 0; i < n; i++) {
                raw_keep(buf[i]);
                if (!reader_byte(&rd, buf[i], msg)) continue;
                if (rq.head - rq.tail >= QUEUE_N) {
                    rq.lost++;
                    continue;
                }
                unsigned at = rq.head++ % QUEUE_N;
                memcpy(rq.q[at].m, msg, 3), rq.q[at].us = us;
                any = 1;
            }
            pthread_mutex_unlock(&queue_lock);
        }
        if (any) {
            ssize_t w = write(rq.wake[1], "x", 1);
            (void)w; // full: a byte is waiting already
        }
    }
    return 0;
}

static int reader_start(void) {
    if (pipe(rq.wake) != 0) return -1;
    for (int i = 0; i < 2; i++) fcntl(rq.wake[i], F_SETFL, fcntl(rq.wake[i], F_GETFL) | O_NONBLOCK);
    rq.head = rq.tail = 0, rq.stop = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // Real time, below the audio: so the time noted is the time the message came.
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param sp = {.sched_priority = 40};
    pthread_attr_setschedparam(&attr, &sp);
    rq.running = pthread_create(&rq.thread, &attr, reader_thread, 0) == 0;
    pthread_attr_destroy(&attr);
    if (!rq.running) rq.running = pthread_create(&rq.thread, 0, reader_thread, 0) == 0; // not allowed real time
    return rq.running ? 0 : -1;
}

static void reader_stop(void) {
    if (rq.running) {
        pthread_mutex_lock(&queue_lock);
        rq.stop = 1;
        pthread_mutex_unlock(&queue_lock);
        pthread_join(rq.thread, 0);
        rq.running = 0;
    }
    for (int i = 0; i < 2; i++)
        if (rq.wake[i] >= 0) close(rq.wake[i]), rq.wake[i] = -1;
}

// A pad message that would overwrite one already in this frame: a second hit of the pad, or a
// second release. It waits for the next frame, so two quick hits on one pad are both played.
static int pad_clash(const struct input *in, const unsigned char m[3]) {
    if ((m[0] & 0x0F) != 9) return 0;
    int kind = m[0] & 0xF0, p = 0;
    while (p < 16 && INPUT_PAD_NOTE[p] != (m[1] & 0x7F)) p++;
    if (p == 16) return 0;
    if (kind == 0x90 && m[2]) return in->pad_hit[p] >= 0;
    if (kind == 0x80 || kind == 0x90) return in->pad_release[p];
    return 0;
}

// The messages waiting, into this frame. 1 if any was taken.
static int reader_take(struct input_dev *dev, struct input *in) {
    int got = 0;
    for (;;) {
        pthread_mutex_lock(&queue_lock);
        if (rq.tail == rq.head || (got && pad_clash(in, rq.q[rq.tail % QUEUE_N].m))) {
            pthread_mutex_unlock(&queue_lock);
            break;
        }
        unsigned char m[3];
        unsigned at = rq.tail++ % QUEUE_N;
        memcpy(m, rq.q[at].m, 3), msg_us = rq.q[at].us;
        pthread_mutex_unlock(&queue_lock);
        input_push(dev, in, m);
        got = 1;
    }
    msg_us = 0;
    return got;
}

static int reader_waiting(void) {
    pthread_mutex_lock(&queue_lock);
    int n = rq.tail != rq.head;
    pthread_mutex_unlock(&queue_lock);
    return n;
}

// How long the pad hits waited for their frame, for the log.
static struct {
    unsigned hits, over10, max_us;
} late;

void panel_pad_timing(unsigned *hits, unsigned *over10, unsigned *max_ms) {
    pthread_mutex_lock(&queue_lock);
    *hits = late.hits, *over10 = late.over10, *max_ms = late.max_us / 1000;
    late.hits = late.over10 = late.max_us = 0;
    pthread_mutex_unlock(&queue_lock);
}

static void note_lateness(struct input *in) {
    long long now = clock_us();
    pthread_mutex_lock(&queue_lock);
    for (int p = 0; p < 16; p++) {
        if (in->pad_hit[p] < 0 || !in->pad_us[p]) continue;
        long long d = now - in->pad_us[p];
        d = d < 0 ? 0 : d > 1000000 ? 1000000 : d;
        in->pad_late_us[p] = (int)d;
        late.hits++;
        if (d > 10000) late.over10++;
        if ((unsigned)d > late.max_us) late.max_us = (unsigned)d;
    }
    pthread_mutex_unlock(&queue_lock);
}

int panel_run(ui_frame frame, void *state) {
    if (!frame || display_open() != 0) return 1;
    if (port_open() != 0) {
        display_close();
        return 1;
    }
    if (reader_start() != 0) {
        reader_stop();
        close(port.fd);
        port.fd = -1;
        display_close();
        return 1;
    }
    port.track = -1, port.powered = -1;
    static uint32_t px[UI_W * UI_H];
    struct input_dev dev = {0};
    struct input in;
    running_dev = &dev;
    lights_off();
    // The stock app's hello: the panel answers with where K1-K3, the main volume and the slider
    // sit (CC 16-20, then CC 100 0), so the volume starts where its knob is (see the capture notes).
    if (backlight.wanted) panel_set_backlight(backlight.wanted); // opening the display may have set it full
    static const unsigned char hello[8] = {0xF0, 0x47, 0x7F, 0x5C, 0x42, 0x00, 0x00, 0xF7};
    port_send(hello, 8);
    input_begin(&in, &dev);
    int stop = 0, wake = 0;
    long long drawn = clock_ms();
    for (;;) {
        // A frame now: the first, or after input, or when the last one asked to be woken.
        struct ui u = {.px = px, .track_led = -1};
        note_lateness(&in);
        stop = frame(&u, &in, state) || u.quit;
        dev.play_during_adjust = u.play_during_adjust;
        display_frame(px);
        lights(&u);
        wake = u.wake_ms, drawn = clock_ms();
        if (stop) break;
        input_begin(&in, &dev);
        int got = input_late_releases(&dev, &in); // a quick tap's release: a frame of its own, now
        if (!got && reader_waiting()) got = reader_take(&dev, &in); // left for this frame by a clash
        while (!got) {
            int wait = 1000;
            if (wake > 0) {
                long long left = drawn + wake - clock_ms();
                wait = left < 0 ? 0 : (int)left;
            }
            // The MIDI inputs too: what they have is read by the frame, so one with
            // something runs a frame, but not sooner than PANEL_EXTRA_MS after the last (a port the
            // frame does not read, as on the title page, must not spin).
            struct pollfd pfd[9] = {{.fd = rq.wake[0], .events = POLLIN}};
            int npfd = 1;
            if (extra_fds) {
                long long since = clock_ms() - drawn;
                if (since >= PANEL_EXTRA_MS) {
                    int fds[8], n = extra_fds(fds, 8);
                    for (int i = 0; i < n; i++) pfd[npfd].fd = fds[i], pfd[npfd].events = POLLIN, pfd[npfd].revents = 0, npfd++;
                } else if (wait > PANEL_EXTRA_MS - since) {
                    wait = (int)(PANEL_EXTRA_MS - since); // look at them again then
                }
            }
            int r = poll(pfd, (nfds_t)npfd, wait);
            if (r < 0 && errno != EINTR) {
                stop = 1;
                break;
            }
            for (int i = 1; r > 0 && i < npfd; i++)
                if (pfd[i].revents) got = 1; // a frame now, to read it
            if (r > 0 && pfd[0].revents) { // everything waiting, into this frame
                char drain[64];
                while (read(rq.wake[0], drain, sizeof drain) > 0) {
                }
                if (reader_take(&dev, &in)) got = 1;
            }
            if (wake > 0 && clock_ms() >= drawn + wake) got = 1; // asked for: a frame with no input
        }
        if (stop) break;
    }
    lights_off();
    reader_stop();
    running_dev = 0;
    close(port.fd);
    port.fd = -1;
    backlight_restore(); // as found, for the stock app
    display_close();
    return 0;
}
