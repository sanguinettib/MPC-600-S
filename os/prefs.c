// Additional Settings (B1 on MIDI Settings): the button and pad lights, the sequencer's
// resolution and swing, the screen's colours, how the knobs take over a value, and the tempo, Timing Correct and swing the
// MPC 600 S starts with. Kept on the card with the settings.
#include "lcd.h"
#include "os.h"
#include "seq_screen.h"
#include <stdio.h>
#include <string.h>

static const char *const BUTTONS[BUTTON_LIGHTS] = {"RED", "WHITE", "PINK", "OFF"};
static const char *const PADS[PAD_LIGHTS] = {"BLUE", "RED", "WHITE", "OFF"};
static const char *const LIT[LIT_PADS] = {"ALL", "WITH SOUND"};
static const char *const RES[SEQ_RES_COUNT] = {"MPC 3000", "MPC 2000", "SP12", "MPC60"};
static const int PPQN[SEQ_RES_COUNT] = {96, 96, 24, 96};
// The order the wheel shows them in (the MPC60 was added after the others were saved as numbers).
static const char *const LOOP_CONV[LOOP_CONVS] = {"IMMEDIATE", "AFTER 1ST LOOP"};
static const int RES_ORDER[SEQ_RES_COUNT] = {SEQ_RES_MPC3000, SEQ_RES_MPC60, SEQ_RES_MPC2000, SEQ_RES_SP1200};
// The settings' fields, in the order they were added (the pages are further down): upstream's,
// then the fork's.
enum { PF_BUTTONS, PF_PADS, PF_THRESH, PF_SCREEN, PF_LAYOUT, PF_RES, PF_USBOUT, PF_BPM, PF_BARS, PF_TC, PF_SWING,
       PF_LOOPCONV, PF_AUTOROOT, PF_RATE, PF_BITS, PF_AA, PF_NORM, PF_THRU, PF_MODE, PF_KNOB, PF_MUTE,
       PF_OUTSDAW, PF_ROUTING, PF_WHEEL, PF_ASRLOOK,
       PF_READER, PF_MACHINE, PF_CLOCK, PF_MBITS, PF_INFILT, PF_NOISE, PF_OUTFILT,
       PF_BACKLIGHT, PF_LITPADS, PF_OUTNOISE, PF_PADBRIGHT, PF_EMPH, PF_PITCH, PF_FIELDS };
static const char *const READERS[READER_MODES] = {"NATIVE", "VARIABLE", "FIXED"};
static const char *const INFILT[MACHINE_INS] = {"CLEAN", "ANALOG", "OFF"};
// The FIXED machine in one choice: each sets the eight fields under it, which can
// still be set by hand (then it reads CUSTOM). Each is the kind of machine its name says, with
// figures typical of it; none is a measurement of one.
static const struct machine_preset {
    const char *name;
    int clock, bits, compand, in, noise, out, hiss, emph, interp;
} MACHINES[] = {
    {"EARLY 8-BIT", 27500, 8, 1, MACHINE_IN_ANALOG, 66, 1, 68, 0, 0}, // the first samplers and sampled drum machines: 8 bits companded
    {"SP 12-BIT", 26040, 12, 0, MACHINE_IN_ANALOG, 72, 0, 74, 0, 0}, // the 12-bit drum sampler: a low clock, outputs with no filter
    {"MPC 12-BIT", 40000, 12, 0, MACHINE_IN_ANALOG, 76, 1, 84, 1, 1}, // the first MPC: a high clock, filtered, quieter
    {"LATE 16-BIT", 44100, 16, 0, MACHINE_IN_CLEAN, 90, 1, 94, 0, 1}}; // the 16-bit machines that followed: clean
#define NMACHINES ((int)(sizeof MACHINES / sizeof MACHINES[0]))

static int machine_preset(const struct os *s) { // the one that is set, or -1
    for (int i = 0; i < NMACHINES; i++) {
        const struct machine_preset *m = &MACHINES[i];
        if (s->reader_clock == m->clock && s->reader_bits == m->bits && s->machine_in == m->in && s->machine_noise == m->noise && s->machine_out == m->out &&
            s->machine_compand == m->compand && s->machine_hiss == m->hiss && s->machine_emph == m->emph && s->machine_interp == m->interp)
            return i;
    }
    return -1;
}
static const char *const MODES[REC_MODES] = {"STEREO", "MONO LFT", "MONO RGT", "MONO LR"};
static const int BITS[] = {4, 8, 12, 16};
static const char *const KNOB_NAMES[KNOB_MODES] = {"CATCH", "JUMP", "SCALE"};

static int clampi(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

void prefs_open(struct os *s) {
    s->screen = OS_PREFS;
    s->cursor_prefs = 0;
    s->rate_edit = 0;
}

// The two-colour buttons: which of their colours light (red alone, white alone, both: pink).
void prefs_apply(struct os *s) {
    static const int STYLE[BUTTON_LIGHTS] = {1, 2, 0, 2};
    s->led_style = STYLE[clampi(s->button_lights, 0, BUTTON_LIGHTS - 1)];
    if (s->set_pad_threshold) s->set_pad_threshold(s->pad_threshold);
    if (s->set_usb_out) s->set_usb_out(s->usb_out);
    if (s->set_led_style) s->set_led_style(s->led_style);
    if (s->set_backlight) s->set_backlight(s->backlight);
    if (s->engine) engine_set_reader(s->engine, s->reader, s->reader_clock, s->reader_bits), engine_set_machine(s->engine, s->machine_in, s->machine_noise, s->machine_out, s->machine_compand, s->machine_hiss, s->machine_emph, s->machine_interp);
    lcd_set_scheme(s->screen_scheme);
    lcd_layout = s->layout;
}

static int is_classic(int hz) {
    int c[16], n = record_classic(c);
    for (int i = 0; i < n; i++)
        if (c[i] == hz) return 1;
    return 0;
}

// Start Sample Rate: the wheel steps the slider's rates, then SET. On SET, pushing the wheel in
// changes the number itself, to any rate the recording pages can take; pushed again, done.
static void change_rate(struct os *s, int d) {
    if (s->rate_edit) {
        int list[96], n = record_rates(list), i = 0;
        while (i < n - 1 && list[i] < s->start_rate) i++;
        s->start_rate = list[clampi(i + d, 0, n - 1)];
        return;
    }
    int c[16], n = record_classic(c), at = n; // n: SET
    if (!s->start_rate_set)
        for (int i = 0; i < n; i++)
            if (c[i] == s->start_rate) at = i;
    at = clampi(at + d, 0, n);
    if (at == n) {
        s->start_rate_set = 1; // the number stays as it was, to change from
    } else {
        s->start_rate_set = 0;
        s->start_rate = c[at];
    }
}

static void change(struct os *s, int f, int d, int shift) {
    switch (f) {
    case PF_BUTTONS: s->button_lights = clampi(s->button_lights + d, 0, BUTTON_LIGHTS - 1); break;
    case PF_PADS: s->pad_lights = clampi(s->pad_lights + d, 0, PAD_LIGHTS - 1); break;
    case PF_THRESH: s->pad_threshold = clampi(s->pad_threshold + d, 1, 60); break;
    case PF_USBOUT: s->usb_out = d > 0; return;
    case PF_RES:
        pthread_mutex_lock(&s->seq.lock);
        {
            int at = 0;
            while (at < SEQ_RES_COUNT - 1 && RES_ORDER[at] != s->seq.res) at++;
            s->seq.res = RES_ORDER[clampi(at + d, 0, SEQ_RES_COUNT - 1)];
        }
        s->seq.swing = seq_swing_step(&s->seq, s->seq.swing, 0); // onto one of its settings
        pthread_mutex_unlock(&s->seq.lock);
        break;
    case PF_SCREEN: s->screen_scheme = clampi(s->screen_scheme + d, 0, SCREEN_SCHEMES - 1); break;
    case PF_LAYOUT: s->layout = clampi(s->layout + d, 0, LAYOUTS - 1); break;
    case PF_BPM: s->start_bpm10 = clampi(s->start_bpm10 + d * (shift ? 1 : 10), 300, 3000); break;
    case PF_BARS: s->start_bars = clampi(s->start_bars + d, 1, SEQ_MAX_BARS); break;
    case PF_TC: s->start_tc = clampi(s->start_tc + d, 0, TC_COUNT - 1); break;
    case PF_SWING: s->start_swing = seq_swing_step(&s->seq, s->start_swing, d); break;
    case PF_LOOPCONV: s->loop_conv = clampi(s->loop_conv + d, 0, LOOP_CONVS - 1); break;
    case PF_AUTOROOT: s->auto_root = d > 0; break;
    case PF_RATE: change_rate(s, d); break;
    case PF_BITS: {
        int i = 0;
        while (i < 3 && BITS[i] != s->start_bits) i++;
        s->start_bits = BITS[clampi(i + d, 0, 3)];
        break;
    }
    case PF_AA: s->start_aa = d > 0; break;
    case PF_NORM: s->start_norm = d > 0; break;
    case PF_THRU: s->start_thru = d > 0; break;
    case PF_MODE: s->start_mode = clampi(s->start_mode + d, 0, REC_MODES - 1); break;
    case PF_KNOB: s->knob_mode = clampi(s->knob_mode + d, 0, KNOB_MODES - 1); return;
    case PF_OUTSDAW: s->outs_daw = d > 0; return; // ON (to start): USB Indiv Out's outputs reported to the DAW
    case PF_READER: s->reader = clampi(s->reader + d, 0, READER_MODES - 1); return;
    case PF_CLOCK: s->reader_clock = clampi(s->reader_clock + d * 100, READER_CLOCK_MIN, READER_CLOCK_MAX); return;
    case PF_MBITS: { // 8 COMP, then 8 to 16
        int b = clampi((s->machine_compand ? READER_BITS_MIN - 1 : s->reader_bits) + d, READER_BITS_MIN - 1, 16);
        s->machine_compand = b < READER_BITS_MIN, s->reader_bits = b < READER_BITS_MIN ? READER_BITS_MIN : b;
        return;
    }
    case PF_MACHINE: { // from CUSTOM a turn up goes to the first, down to the last
        int at = machine_preset(s), to = at < 0 ? (d > 0 ? 0 : NMACHINES - 1) : clampi(at + d, 0, NMACHINES - 1);
        const struct machine_preset *m = &MACHINES[to];
        s->reader_clock = m->clock, s->reader_bits = m->bits, s->machine_in = m->in, s->machine_noise = m->noise, s->machine_out = m->out;
        s->machine_compand = m->compand, s->machine_hiss = m->hiss, s->machine_emph = m->emph, s->machine_interp = m->interp;
        return;
    }
    case PF_INFILT: s->machine_in = clampi(s->machine_in + d, 0, MACHINE_INS - 1); return;
    case PF_NOISE:
    case PF_OUTNOISE: { // OFF, then from the quietest up
        int *db = f == PF_NOISE ? &s->machine_noise : &s->machine_hiss;
        int n = *db ? MACHINE_NOISE_MAX + 1 - *db : 0; // 0 OFF, 1 the quietest
        n = clampi(n + d, 0, MACHINE_NOISE_MAX + 1 - MACHINE_NOISE_MIN);
        *db = n ? MACHINE_NOISE_MAX + 1 - n : 0;
        return;
    }
    case PF_OUTFILT: s->machine_out = d > 0; return;
    case PF_EMPH: s->machine_emph = d > 0; return;
    case PF_PITCH: s->machine_interp = d > 0; return;
    case PF_PADBRIGHT: s->pad_bright = clampi(s->pad_bright + d, 1, PAD_BRIGHT_LEVELS); return;
    case PF_BACKLIGHT: s->backlight = clampi(s->backlight + d, 1, PANEL_BACKLIGHT_LEVELS); return;
    case PF_LITPADS: s->lit_pads = clampi(s->lit_pads + d, 0, LIT_PADS - 1); return;
    case PF_ASRLOOK: s->asr_look_off = d < 0; return; // ON (to start): the Effects pages in the ASR-10's purple
    case PF_ROUTING: rack_routing(s, d > 0 ? ROUTE_CLASSIC : ROUTE_RACK); return; // SIMPLE (to start) or CLASSIC
    case PF_WHEEL: s->wheel_fields = d > 0; return; // VALUE (to start): SHIFT + turn moves the cursor; FIELD: the turn does
    case PF_MUTE: // NEXT NOTE (to start) or AT ONCE
        pthread_mutex_lock(&s->seq.lock);
        s->seq.mute_next = d > 0;
        if (!s->seq.mute_next) seq_tracks_heard(s); // a muted track's sounds still playing go silent now
        pthread_mutex_unlock(&s->seq.lock);
        return;
    }
    if (f >= PF_RATE) record_apply_start(s); // every recording page, now
}

// The pages: what is on each, in the order the cursor takes. A page is one subject, named by the
// rule under its title, and everything on it is in the one font every page uses, a field a row.
// (The field numbers above are the order they were added in, and stay.)
#define PF_PAGES 6
#define PF_PAGE_MAX 10
static const struct {
    const char *subject;
    int f[PF_PAGE_MAX + 1]; // -1 ends
} PAGES[PF_PAGES] = {
    {"Lights and Controls", {PF_BUTTONS, PF_PADS, PF_PADBRIGHT, PF_LITPADS, PF_BACKLIGHT, PF_SCREEN, PF_LAYOUT, PF_THRESH, PF_KNOB, PF_WHEEL, -1}},
    {"Sequencer", {PF_RES, PF_BPM, PF_BARS, PF_TC, PF_SWING, PF_MUTE, -1}},
    {"Sound Reader", {PF_READER, PF_MACHINE, PF_CLOCK, PF_MBITS, PF_PITCH, PF_EMPH, PF_INFILT, PF_NOISE, PF_OUTFILT, PF_OUTNOISE, -1}},
    {"Recording", {PF_LOOPCONV, PF_AUTOROOT, PF_RATE, PF_BITS, PF_AA, PF_NORM, PF_THRU, PF_MODE, -1}},
    {"USB", {PF_USBOUT, PF_OUTSDAW, -1}},
    {"Effects", {PF_ROUTING, PF_ASRLOOK, -1}},
};
// Where each field is on its page: row, and the column of its value.
static const struct {
    int row, col;
} AT[PF_FIELDS] = {
    [PF_BUTTONS] = {4, 15}, [PF_PADS] = {5, 15},   [PF_PADBRIGHT] = {6, 15}, [PF_LITPADS] = {7, 15}, [PF_BACKLIGHT] = {8, 15}, [PF_SCREEN] = {9, 12}, [PF_LAYOUT] = {10, 12}, // (three columns in: the longest screen name, whole)
    [PF_THRESH] = {11, 15}, [PF_KNOB] = {12, 15},  [PF_WHEEL] = {13, 15},
    [PF_RES] = {5, 14},     [PF_BPM] = {7, 14},    [PF_BARS] = {8, 14},    [PF_TC] = {9, 14},        [PF_SWING] = {10, 14}, [PF_MUTE] = {12, 14},
    [PF_READER] = {4, 12},  [PF_MACHINE] = {5, 12}, [PF_CLOCK] = {6, 12},  [PF_MBITS] = {7, 12},     [PF_PITCH] = {8, 12}, [PF_EMPH] = {9, 12}, [PF_INFILT] = {10, 12}, [PF_NOISE] = {11, 12}, [PF_OUTFILT] = {12, 12}, [PF_OUTNOISE] = {13, 12},
    [PF_LOOPCONV] = {4, 10}, [PF_AUTOROOT] = {5, 17}, [PF_RATE] = {7, 14}, [PF_BITS] = {8, 14},      [PF_AA] = {9, 14},     [PF_NORM] = {10, 14}, [PF_THRU] = {11, 14}, [PF_MODE] = {12, 14},
    [PF_USBOUT] = {4, 15},  [PF_OUTSDAW] = {5, 15},
    [PF_ROUTING] = {4, 12}, [PF_ASRLOOK] = {9, 12},
};

// A field that is there as things are set. The machine's fields are Reader FIXED's; with FIXED the
// machine has the rate and bits of every take, so the recording ones for them are not.
static int field_shown(const struct os *s, int f) {
    if (f == PF_MACHINE || f == PF_CLOCK || f == PF_MBITS || f == PF_INFILT || f == PF_NOISE || f == PF_OUTFILT || f == PF_OUTNOISE || f == PF_EMPH || f == PF_PITCH) return s->reader == READER_FIXED;
    if (f == PF_RATE || f == PF_BITS || f == PF_AA) return s->reader != READER_FIXED;
    if (f == PF_ASRLOOK) return fx_has_asr(); // the look of effects this build may not have
    return 1;
}

static int page_of(int f) {
    for (int p = 0; p < PF_PAGES; p++)
        for (int i = 0; PAGES[p].f[i] >= 0; i++)
            if (PAGES[p].f[i] == f) return p;
    return 0;
}

// The fields of a page that are shown, in order; how many.
static int page_fields(const struct os *s, int page, int *list) {
    int n = 0;
    for (int i = 0; PAGES[page].f[i] >= 0; i++)
        if (field_shown(s, PAGES[page].f[i])) list[n++] = PAGES[page].f[i];
    return n;
}

void prefs_frame(struct os *s, struct ui *u, const struct input *in) {
    int page = page_of(s->cursor_prefs), list[PF_PAGE_MAX], count;
    if (input_down(in, IN_B1)) { // <MIDI>: back to MIDI Settings
        s->screen = OS_MIDI;
        s->rate_edit = 0;
        ui_wake(u, 1);
        return;
    }
    if (input_down(in, IN_B3)) { // <Page 2> and on, round to <Page 1>
        page = (page + 1) % PF_PAGES;
        s->cursor_prefs = PAGES[page].f[0];
        s->rate_edit = 0;
        ui_wake(u, 1);
    }
    count = page_fields(s, page, list);
    int at = 0;
    for (int i = 0; i < count; i++)
        if (list[i] == s->cursor_prefs) at = i;
    s->cursor_prefs = list[at]; // (a field that has just gone: the page's first)
    if (in->encoder_press && s->cursor_prefs == PF_RATE && s->start_rate_set && !in->shift) {
        s->rate_edit = !s->rate_edit; // SET: the number, and back
    } else if (os_wheel_moves(s, in)) {
        s->rate_edit = 0;
        s->cursor_prefs = list[os_cursor_step(s, in, at, count)];
    }
    int wheel = os_wheel_value(s, in), pm = input_down(in, IN_PLUS) - input_down(in, IN_MINUS), d = wheel + pm;
    if (d) {
        if (wheel) change(s, s->cursor_prefs, wheel, os_wheel_fine(s, in));
        if (pm) change(s, s->cursor_prefs, pm, s->cursor_prefs == PF_BPM); // - and + on Start BPM: a tenth at a time
        prefs_apply(s);
        s->fx_save_at = (s->frame_ms ? s->frame_ms : 1) + 1500; // with the other settings, in a moment
        ui_wake(u, 1);
    }
    count = page_fields(s, page, list); // (the Reader may just have changed)
    char v[32];
    lcd_text(u, 0, KEY_ROW, "<MIDI>");
    static const char *const NEXT[PF_PAGES] = {"<Page 2>", "<Page 3>", "<Page 4>", "<Page 5>", "<Page 6>", "<Page 1>"};
    lcd_text(u, 18, KEY_ROW, NEXT[page]);
    snprintf(v, sizeof v, "Additional Settings %d", page + 1);
    lcd_rule(u, TITLE_ROW, v);
    lcd_rule(u, 3, PAGES[page].subject);
    lcd_rule(u, BOTTOM_ROW, 0);
    const char *labels[PF_FIELDS] = {"Button Lights:", "Pad Lights:", "Pad Thresh:", "Screen:", "Layout:", "", "USB Audio Out:", "Start BPM:", "Start Bars:",
                                     "Start TC:", "Start Swing:", "Loop Conv:", "Root Auto-Detect:", "Sample Rate:", "Bit Rate:", "Anti-Aliasing:",
                                     "Normalize:", "Input Thru:", "Rec Mode:", "Knob Mode:", "Track Mute:",
                                     "Outs to DAW:", "FX Routing:", "Wheel Turn:", "ASR-10 Look:",
                                     "Reader:", "Machine:", "Clock:", "Bits:", "In Filter:", "In Noise:", "Out Filter:", "Backlight:", "Lit Pads:", "Out Noise:", "Pad Bright:", "Emphasis:", "Pitch:"};
    char bpm[12], sw[8], bars[8], thresh[8], rate[16], bits[8], clock[12], mbits[8], light[8], pbright[8], noise[12], hiss[12];
    snprintf(pbright, sizeof pbright, "%d", s->pad_bright);
    snprintf(light, sizeof light, "%d", s->backlight);
    if (s->machine_compand) snprintf(mbits, sizeof mbits, "8 COMP");
    else snprintf(mbits, sizeof mbits, "%d", s->reader_bits);
    if (s->machine_noise) snprintf(noise, sizeof noise, "-%d dB", s->machine_noise);
    else snprintf(noise, sizeof noise, "OFF");
    if (s->machine_hiss) snprintf(hiss, sizeof hiss, "-%d dB", s->machine_hiss);
    else snprintf(hiss, sizeof hiss, "OFF");
    snprintf(clock, sizeof clock, "%d.%d kHz", s->reader_clock / 1000, s->reader_clock % 1000 / 100);
    snprintf(thresh, sizeof thresh, "%d", s->pad_threshold);
    snprintf(bars, sizeof bars, "%d", s->start_bars);
    snprintf(bpm, sizeof bpm, "%d.%d", s->start_bpm10 / 10, s->start_bpm10 % 10);
    snprintf(sw, sizeof sw, "%d%%", seq_swing_step(&s->seq, s->start_swing, 0));
    snprintf(bits, sizeof bits, "%d", s->start_bits);
    int r = s->start_rate;
    if (s->rate_edit) snprintf(rate, sizeof rate, ">%d.%02d kHz", r / 1000, r % 1000 / 10); // being changed
    else if (s->start_rate_set) snprintf(rate, sizeof rate, "SET %d.%02dk", r / 1000, r % 1000 / 10);
    else snprintf(rate, sizeof rate, "%d.%02d kHz", r / 1000, r % 1000 / 10);
    const char *values[PF_FIELDS] = {BUTTONS[s->button_lights], PADS[s->pad_lights], thresh, lcd_scheme_name(s->screen_scheme),
                                     lcd_layout_name(s->layout), RES[s->seq.res], s->usb_out ? "ON" : "OFF", bpm, bars, seq_tc_name(s->start_tc), sw, LOOP_CONV[s->loop_conv], s->auto_root ? "ON" : "OFF", rate, bits,
                                     s->start_aa ? "ON" : "OFF", s->start_norm ? "ON" : "OFF",
                                     s->start_thru ? "ALWAYS ON" : "OFF", MODES[s->start_mode], KNOB_NAMES[s->knob_mode],
                                     s->seq.mute_next ? "NEXT NOTE" : "AT ONCE", s->outs_daw ? "ON" : "OFF",
                                     s->fx_routing == ROUTE_RACK ? "V2.2" : "CLASSIC", s->wheel_fields ? "FIELD" : "VALUE", s->asr_look_off ? "OFF" : "ON",
                                     READERS[s->reader], machine_preset(s) < 0 ? "CUSTOM" : MACHINES[machine_preset(s)].name, clock, mbits,
                                     INFILT[s->machine_in], noise, s->machine_out ? "ON" : "OFF", light, LIT[s->lit_pads], hiss, pbright, s->machine_emph ? "ON" : "OFF", s->machine_interp ? "SMOOTH" : "STEPPED"};
    for (int i = 0; i < count; i++) {
        int f = list[i];
        lcd_text(u, 0, AT[f].row, labels[f]);
        snprintf(v, sizeof v, " %s ", values[f]);
        if (s->cursor_prefs == f) lcd_inverse(u, AT[f].col, AT[f].row, v);
        else lcd_text(u, AT[f].col, AT[f].row, v);
    }
    if (page == 1) { // the resolution, and under it the machine whose timing and swing it is taken from (the setting)
        snprintf(v, sizeof v, "Sequencer Res: %dPPQN", PPQN[s->seq.res]);
        lcd_text(u, 0, 4, v);
    } else if (page == 2) {
        static const char *const ABOUT[READER_MODES][4] = {
            {"NATIVE: every sound held", "on the engine's 44.1 kHz", "clock, in MPC60 pitch", "steps. As before."},
            {"VARIABLE: a DAC clocked at", "each sound's rate times", "its pitch: no aliasing up,", "the DAC's images down."},
            {"", "", "", ""}}; // (FIXED: the machine's fields are there)
        for (int i = 0; i < 4 && s->reader != READER_FIXED; i++) lcd_text(u, 0, 6 + i, ABOUT[s->reader][i]);
    } else if (page == 3) {
        if (s->reader != READER_FIXED) {
            lcd_rule(u, 6, "Recording Starts With");
        } else { // the machine has them: said, not set
            static const int HAS[3] = {PF_RATE, PF_BITS, PF_AA};
            for (int i = 0; i < 3; i++) {
                lcd_text(u, 0, AT[HAS[i]].row, labels[HAS[i]]);
                lcd_text(u, AT[HAS[i]].col + 1, AT[HAS[i]].row, "MACHINE");
            }
        }
    } else if (page == 4) {
        lcd_text(u, 0, 7, "ON: what is on each output");
        lcd_text(u, 0, 8, "goes to the DAW over USB");
        lcd_text(u, 0, 9, "MIDI (LA DAW names its");
        lcd_text(u, 0, 10, "tracks from it).");
        lcd_text(u, 0, 11, "OFF: nothing is sent.");
    } else if (page == 5) {
        if (s->fx_routing == ROUTE_RACK) {
            lcd_text(u, 0, 5, "KNOB FX: the Effects page.");
            lcd_text(u, 0, 6, "Mixer K1-K3: sends A-C.");
        } else {
            lcd_text(u, 0, 5, "KNOB FX: the nine Track FX");
            lcd_text(u, 0, 6, "sends, as before 2.2.");
        }
        if (field_shown(s, PF_ASRLOOK)) {
            lcd_text(u, 0, 10, "The Effects pages in the");
            lcd_text(u, 0, 11, s->asr_look_off ? "screen colours chosen." : "ASR-10's purple.");
        }
    }
}

// Each frame: the pads in their colour, dimmed while pressed (harder, dimmer); off once.
// Lit Pads WITH SOUND: the others dark (s->pads_have, from the page's frame).
void prefs_pad_lights(struct os *s, struct ui *u) {
    static const int RGB[PAD_LIGHTS][3] = {{40, 90, 127}, {127, 0, 0}, {127, 127, 127}, {0, 0, 0}}; // light blue, red, white
    if (s->pad_lights == PAD_LIGHT_OFF) {
        // Just turned off, or the first seconds after power-on (the stock app may leave a pad
        // lit as it stops, and a pad's light can arrive late): dark.
        if (s->pads_lit || s->frame_ms < s->start_ms + 3000)
            for (int i = 0; i < 16; i++) ui_led(u, i, 0, 0, 0);
        s->pads_lit = 0;
        return;
    }
    s->pads_lit = 1;
    // Pad Bright: each step about two thirds of the one above (an even step to the eye).
    static const float BRIGHT[PAD_BRIGHT_LEVELS] = {0.12f, 0.2f, 0.33f, 0.5f, 0.72f, 1.0f};
    // The selected pad, to be told from the rest at any brightness: white, or amber among white ones.
    static const int SEL[PAD_LIGHTS][3] = {{127, 127, 127}, {127, 127, 127}, {127, 60, 0}, {0, 0, 0}};
    float bright = BRIGHT[clampi(s->pad_bright, 1, PAD_BRIGHT_LEVELS) - 1];
    // A muted pad (or track): another colour, and dimmer than the pads that play. Red; white among red ones.
    static const int MUTED[PAD_LIGHTS][3] = {{127, 0, 0}, {127, 127, 127}, {127, 0, 0}, {0, 0, 0}};
    for (int i = 0; i < 16; i++) {
        int mark = s->pad_mark[i], muted = mark == PAD_MARK_MUTED;
        int sel = i == s->pads_sel || mark == PAD_MARK_PICKED; // (a soloed one, the next sequence: as the selected pad)
        const int *c = muted ? MUTED[s->pad_lights] : sel ? SEL[s->pad_lights] : RGB[s->pad_lights];
        float k = s->pad_level[i] > 0 ? 1.0f - 0.65f * s->pad_level[i] / 127.0f : 1.0f;
        if (muted) k *= bright * 0.6f < 0.12f ? 0.12f : bright * 0.6f; // (never too dim to see)
        else k *= sel && bright < 0.5f ? 0.5f : bright; // (the selected one never very dim)
        // Its sound just started: a flash, to full from a dim light, down from a bright one. (Not
        // under a finger: the pad pressed is dimmer already.)
        if ((s->pads_flash >> i & 1) && !s->pad_level[i]) k = k >= 0.6f ? k * 0.3f : 1.0f;
        if (!sel && !muted && !(s->pads_have >> i & 1)) k = 0; // no sound on it: dark (the selected pad shows, empty or not)
        int rgb[3];
        for (int j = 0; j < 3; j++) rgb[j] = c[j] && k > 0 ? clampi((int)(c[j] * k + 0.5f), 1, 127) : 0;
        ui_led(u, i, rgb[0], rgb[1], rgb[2]);
    }
}

void prefs_save_line(const struct os *s, char *b, size_t n) {
    // Upstream's fields as upstream writes them; then, after a ';', the fork's. Upstream's reader
    // stops at the ';', so a file goes between the two and each keeps what it knows.
    snprintf(b, n, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,1,%d,%d,%d;%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", s->button_lights, s->pad_lights, s->seq.res,
             s->screen_scheme, s->start_bpm10, s->start_tc, s->start_swing, s->start_bars, s->inst_gain, s->inst_bright,
             s->pad_threshold, s->loop_conv, s->start_rate, s->start_bits, s->start_aa, s->start_norm, s->start_thru, s->start_mode,
             s->auto_root, s->knob_mode, s->usb_out, s->layout, s->usb_outs, s->outs_by_track, s->outs_keep, s->outs_layout, s->seq.mute_next, s->outs_daw, s->wheel_fields, s->fx_routing == ROUTE_CLASSIC ? 2 : 1, s->asr_look_off ? 2 : 1,
             s->backlight, s->lit_pads, s->reader, s->reader_clock, s->reader_bits, s->machine_in, s->machine_noise,
             s->machine_out, s->machine_compand, s->machine_hiss, s->pad_bright, s->machine_emph, s->machine_interp);
}

// The fork's fields, in the order they were added: w[0] to w[n - 1].
#define PF_FORK 13
static void load_fork(struct os *s, const int *w, int n) {
    if (n >= 1 && w[0] >= 1 && w[0] <= PANEL_BACKLIGHT_LEVELS) s->backlight = w[0]; // anything else: as it is
    if (n >= 2) s->lit_pads = clampi(w[1], 0, LIT_PADS - 1);
    if (n >= 10 && (w[9] == 0 || (w[9] >= MACHINE_NOISE_MIN && w[9] <= MACHINE_NOISE_MAX))) s->machine_hiss = w[9];
    if (n >= 11 && w[10] >= 1 && w[10] <= PAD_BRIGHT_LEVELS) s->pad_bright = w[10];
    if (n >= 13) s->machine_interp = w[12] != 0;
    if (n >= 12) s->machine_emph = w[11] != 0;
    if (n >= 9) s->machine_compand = w[8] != 0;
    if (n >= 8) s->machine_in = clampi(w[5], 0, MACHINE_INS - 1), s->machine_out = w[7] != 0;
    if (n >= 8 && (w[6] == 0 || (w[6] >= MACHINE_NOISE_MIN && w[6] <= MACHINE_NOISE_MAX))) s->machine_noise = w[6];
    if (n >= 5) s->reader_bits = clampi(w[4], READER_BITS_MIN, 16);
    if (n >= 4) s->reader = clampi(w[2], 0, READER_MODES - 1), s->reader_clock = clampi(w[3], READER_CLOCK_MIN, READER_CLOCK_MAX);
}

void prefs_load_line(struct os *s, const char *line) {
    int v[30 + PF_FORK], w[PF_FORK];
    int got = sscanf(line, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3],
                     &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &v[15], &v[16], &v[17], &v[18],
                     &v[19], &v[20], &v[21], &v[22], &v[23], &v[24], &v[25], &v[26], &v[27], &v[28], &v[29], &v[30], &v[31],
                     &v[32], &v[33], &v[34], &v[35], &v[36], &v[37], &v[38], &v[39], &v[40], &v[41], &v[42]);
    const char *fork = strchr(line, ';');
    if (fork) {
        load_fork(s, w, sscanf(fork + 1, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &w[0], &w[1], &w[2], &w[3], &w[4], &w[5], &w[6], &w[7], &w[8], &w[9], &w[10], &w[11], &w[12]));
    } else if (got > 30 && (v[30] == 0 || v[30] > 2 || (got == 30 + PF_FORK && v[33] >= READER_CLOCK_MIN && v[33] <= READER_CLOCK_MAX))) {
        // Saved by the fork before 2.2: its fields came straight after the first 30, where upstream's
        // FX Routing and ASR-10 Look (each 1 or 2) are now. All 13 of them with a Clock where the
        // Clock was, or a Backlight that is neither 1 nor 2: the fork's. (A shorter line with
        // Backlight 1 or 2 is read as upstream's.)
        load_fork(s, v + 30, got - 30);
        got = 30;
    }
    // Track Mute: as saved from 2.0K on (the ,1 at the end). Before, AT ONCE was saved whether
    // chosen or not, so those start at NEXT NOTE, the new default.
    if (got >= 29 && v[28] == 1) s->seq.mute_next = v[26] != 0;
    if (got >= 28) s->outs_daw = v[27] != 0;
    if (got >= 30) s->wheel_fields = v[29] != 0;
    s->fx_routing = got >= 31 && v[30] == 2 ? ROUTE_CLASSIC : ROUTE_RACK; // 2 CLASSIC; else SIMPLE, the default
    s->asr_look_off = got >= 32 && v[31] == 2; // 2 OFF; else ON, the default
    if (got >= 26) s->outs_layout = v[25] != 0;
    if (got >= 25) s->usb_outs = v[22] != 0, s->outs_by_track = v[23] != 0, s->outs_keep = v[24] != 0;
    if (got >= 22) s->layout = clampi(v[21], 0, LAYOUTS - 1);
    if (got >= 21) s->usb_out = v[20] != 0;
    if (got >= 19) s->auto_root = v[18] != 0;
    if (got >= 20) s->knob_mode = clampi(v[19], 0, KNOB_MODES - 1);
    if (got >= 10) s->inst_gain = clampi(v[8], 0, 30), s->inst_bright = clampi(v[9], 0, 100);
    if (got >= 11) s->pad_threshold = clampi(v[10], 1, 60);
    // The old default, 12, in a file from before 2.0 (which had 22 fields; 2.0 wrote 26): now 30,
    // against stray presses. In a later file a 12 was chosen, and stays.
    if (got >= 11 && got < 26 && v[10] == 12) s->pad_threshold = 30;
    if (got >= 12) s->loop_conv = clampi(v[11], 0, LOOP_CONVS - 1);
    if (got >= 18) { // the Start recording values: onto every recording page
        int list[96], n = record_rates(list), ok = 0;
        for (int i = 0; i < n; i++) ok |= list[i] == v[12];
        if (ok) s->start_rate = v[12];
        s->start_rate_set = !is_classic(s->start_rate);
        if (v[13] == 4 || v[13] == 8 || v[13] == 12 || v[13] == 16) s->start_bits = v[13];
        s->start_aa = v[14] != 0, s->start_norm = v[15] != 0, s->start_thru = v[16] != 0;
        s->start_mode = clampi(v[17], 0, REC_MODES - 1);
        record_apply_start(s);
    }
    if (got != 4 && got < 7) return; // 4: saved before the Start settings, which keep their defaults
    if (got >= 8) s->start_bars = clampi(v[7], 1, SEQ_MAX_BARS);
    if (got >= 7) {
        s->start_bpm10 = clampi(v[4], 300, 3000);
        s->start_tc = clampi(v[5], 0, TC_COUNT - 1);
        s->start_swing = clampi(v[6], 50, 75);
    }
    s->button_lights = clampi(v[0], 0, BUTTON_LIGHTS - 1);
    s->pad_lights = clampi(v[1], 0, PAD_LIGHTS - 1);
    s->seq.res = clampi(v[2], 0, SEQ_RES_COUNT - 1);
    s->seq.swing = seq_swing_step(&s->seq, s->seq.swing, 0);
    s->screen_scheme = clampi(v[3], 0, SCREEN_SCHEMES - 1);
    prefs_apply(s);
}

// At power-on: every sequence at Start BPM and Start Bars (all empty then), and Timing Correct
// (and Note Repeat's rate with it) and swing as set.
void prefs_startup(struct os *s) {
    struct seq *sq = &s->seq;
    pthread_mutex_lock(&sq->lock);
    for (int i = 0; i < SEQ_COUNT; i++) sq->sequence[i].tempo10 = s->start_bpm10, sq->sequence[i].bars = s->start_bars;
    sq->tc = s->start_tc;
    // Note Repeat starts at the same value: 1/4 to 1/32T as they are; Repeat has no 1/64, so
    // 1/64 and 1/64T start at 1/32 and 1/32T, and OFF at 1/16.
    sq->rep_rate = s->start_tc < REP_RATES ? s->start_tc : s->start_tc == TC_OFF ? REP_16 : s->start_tc - 2;
    sq->rep_alt = -1;
    sq->swing = seq_swing_step(sq, s->start_swing, 0);
    pthread_mutex_unlock(&sq->lock);
}
