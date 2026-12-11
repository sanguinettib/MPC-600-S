// PAD FX: Print Effects. One effect printed onto the selected pad's sound: what the pad plays
// (its trim) goes through the effect, its tail is added, and the result replaces the sound
// on the pad. The original stays in memory, and Undo brings it back.
//
// KNOB FX: Input Effects. A chain of up to seven effects on the live input, heard through
// Input Thru and recorded with them (Rec: WET) or clean (DRY). Presets for guitar and
// vintage keys start it off. The chain is kept on the card with the settings.
#include "lcd.h"
#include "os.h"
#include "seq_screen.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PRINT_PAD (-4)    // the engine pad <Play> plays the print on
#define PRINT_TAIL_MAX 100 // tenths of a second
#define SAVE_DELAY_MS 2000 // the chain is written this long after the last change

static double tempo(const struct os *s) {
    int t = seq_tempo(&s->seq);
    return t > 0 ? t / 10.0 : 120;
}

static void knobs_free(struct os *s) { // after a new effect, the knobs catch up with it again
    for (int k = 0; k < 3; k++) s->knob_caught[k] = 0;
}

// K1-K3 on 0..127 controls: each takes over once it reaches the value, like everywhere.
// Returns which knob moved (0..2), or -1.
static int knob_params(struct os *s, const struct input *in, int *p) {
    int moved = -1;
    for (int k = 0; k < 3; k++) {
        if (!in->knob_moved[k]) continue;
        int last = s->knob_last[k], now = in->knob[k], at = p[k];
        s->knob_last[k] = now;
        int pos = os_knob_take(s, &s->knob_caught[k], last, now, at);
        if (pos >= 0) p[k] = pos;
        moved = k;
    }
    return moved;
}

static int clamp(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void draw_field(struct ui *u, int col, int row, const char *v, int on) {
    char b[32];
    snprintf(b, sizeof b, " %s ", v);
    if (on) lcd_inverse(u, col, row, b);
    else lcd_text(u, col, row, b);
}

// The Effects page's drawing helpers (defined with it), used by Print Effects too.
#define SMALL_W 6
static int col_x(int col);
static void small(struct ui *u, int x, int y, const char *t);
static void small_right(struct ui *u, int y, const char *t);
static void field_y(struct ui *u, int col, int y, const char *t, int on);
static void text_y(struct ui *u, int col, int y, const char *t);
static void key_cap(struct ui *u, int col, const char *t);
static void hline(struct ui *u, int x, int y, int w);

// ---- Print Effects ----

enum { P_CAT, P_FX, P_1, P_2, P_3, P_TAIL, P_PAD, P_FIELDS };

static void print_set_type(struct os *s, int type) {
    s->print_type = type;
    s->print_page = 0;
    for (int i = 0; i < FX_PARAMS; i++) s->print_p[i] = fx_param_default(type, i);
    if (fx_is_asr(type)) { // its first variation, as the ASR-10 loads it
        knobs_free(s);
        return;
    }
    // A printed sound starts with a short tail: reverbs at a third of their Decay, delays
    // with fewer repeats. The controls still reach as long as on Input Effects.
    int c = fx_cat_of(type);
    if (c == FXC_REVERB) s->print_p[0] = s->print_p[0] / 3;
    if (c == FXC_DELAY && type != FX_SLAP && type != FX_TAPE) s->print_p[1] = s->print_p[1] / 2;
    if (type == FX_TAPE) s->print_p[1] = s->print_p[1] / 2;
    knobs_free(s);
}

static int ecat_of(int type);

void print_open(struct os *s) {
    if (s->screen != OS_PRINT && s->screen != OS_INFX) s->print_return = s->screen;
    s->screen = OS_PRINT;
    s->cursor_print = 0;
    s->print_cat = s->print_type > FX_OFF && s->print_type < FX_COUNT ? ecat_of(s->print_type) : 0; // CATEGORY starts on the effect's
    knobs_free(s);
}

// The selected pad's sound through the effect, at 44.1 kHz in stereo: its trim played as the
// engine plays it (a lower rate's samples held), then the tail. NULL with the reason in *why.
static struct sample *print_render(struct os *s, const char **why) {
    const struct os_pad *pad = &s->pads[s->selected];
    const struct sample *src = pad->s;
    if (!src) {
        *why = "Pad is empty";
        return 0;
    }
    if (!s->print_fx && !(s->print_fx = fx_new())) {
        *why = "Out of memory";
        return 0;
    }
    struct fx *f = s->print_fx;
    fx_set(f, s->print_type);
    for (int i = 0; i < FX_PARAMS; i++) f->p[i] = s->print_p[i];
    f->bpm = tempo(s);
    long st = pad->p.start, en = pad->p.end;
    if (en > src->frames || en <= 0) en = src->frames;
    if (st < 0 || st >= en) st = 0;
    long n = (long)((double)(en - st) * ENGINE_RATE / src->rate);
    if (n < 1) n = 1;
    double tail_s = s->print_tail ? s->print_tail / 10.0 : fx_tail_seconds(f);
    long tail = (long)(tail_s * ENGINE_RATE), total = n + tail;
    struct sample *out = sample_new((int32_t)total, 2, ENGINE_RATE);
    if (!out) {
        *why = "Out of memory";
        return 0;
    }
    for (long i = 0; i < total; i++) {
        float l = 0, r = 0;
        if (i < n) {
            long j = st + (long)((double)i * src->rate / ENGINE_RATE);
            if (j >= en) j = en - 1;
            l = src->data[j * src->channels];
            r = src->channels > 1 ? src->data[j * src->channels + 1] : l;
        }
        out->data[i * 2] = l, out->data[i * 2 + 1] = r;
    }
    for (long i = 0; i < total; i += 1024) fx_process(f, out->data + i * 2, (int)(total - i < 1024 ? total - i : 1024));
    if (!s->print_tail) { // AUTO: the tail ends where it falls below -54 dB
        long last = n;
        for (long i = total - 1; i >= n; i--)
            if (out->data[i * 2] > 0.002f || out->data[i * 2] < -0.002f || out->data[i * 2 + 1] > 0.002f ||
                out->data[i * 2 + 1] < -0.002f) {
                last = i + 1;
                break;
            }
        out->frames = (int32_t)last;
    }
    return out;
}

static void print_preview(struct os *s, struct ui *u) {
    const char *why = "";
    struct sample *n = print_render(s, &why);
    if (!n) {
        os_toast(s, u, why);
        return;
    }
    if (s->print_preview) engine_retire(s->engine, s->print_preview);
    s->print_preview = n;
    struct pad_params p = s->pads[s->selected].p; // as the pad would play it
    p.start = 0, p.end = n->frames, p.loop = 0, p.loop_on = 0, p.reverse = 0, p.gate = 0;
    p.mono = 1, p.mute_group = 0, p.also_pad = 0, p.soft_start_ms = 0, p.synth = 0, p.layers = 1;
    engine_note_on(s->engine, PRINT_PAD, 127, n, &p);
}

static void print_now(struct os *s, struct ui *u) {
    int slot = s->selected;
    struct os_pad *pad = &s->pads[slot];
    const char *why = "";
    struct sample *old = pad->s, *n = print_render(s, &why);
    if (!n) {
        os_toast(s, u, why);
        return;
    }
    int kept = 0;
    for (int i = 0; i < s->nmemory; i++) kept |= s->memory[i].s == old;
    if (!kept && os_memory_add(s, old, pad->name) != 0) {
        sample_free(n);
        os_toast(s, u, "Memory full");
        return;
    }
    os_undo_save(s, "Print FX");
    struct pad_params keep = pad->p;
    long st = keep.start < 0 || keep.start >= old->frames ? 0 : keep.start;
    char name[40];
    snprintf(name, sizeof name, "%.16s-%s", pad->name, fx_short(s->print_type));
    os_pad_assign(s, slot, n, name);
    pad->p = keep; // the trim is the whole print now; a loop keeps its place in the sound
    pad->p.start = 0;
    pad->p.end = n->frames;
    long loop = (long)((double)(keep.loop - st) * ENGINE_RATE / old->rate);
    pad->p.loop = (int32_t)(loop < 0 || loop >= n->frames ? 0 : loop);
    os_pad_push(s, slot);
    os_toast(s, u, "Done"); // the original is in memory
}

static int ecat_of(int type);
static const char *ecat_name(int c);
static int ecat_first(int c);
static int ecat_step(int type, int d, int c);
#define ECATS (FX_CATS + 1) // ASR, then ours
#define ECAT_LO (fx_has_asr() ? 0 : 1) // (ours only, in a build without the ASR-10 effects)

// In the ASR-10's look, as the Effects page: CATEGORY (ASR first, its default), EFFECT, the
// controls three at a time on K1-K3 (SHIFT + B2 / B3 the page), the slider the one under the cursor.
void print_frame(struct os *s, struct ui *u, const struct input *in) {
    if (input_down(in, IN_B1) && !in->shift) { // <EXIT>
        s->screen = s->print_return == OS_PRINT || s->print_return == OS_INFX ? OS_MAIN : s->print_return;
        ui_wake(u, 1);
        return;
    }
    if (s->print_type <= FX_OFF || s->print_type >= FX_COUNT) print_set_type(s, ecat_first(0) > FX_OFF ? ecat_first(0) : FX_MPC_HALL);
    int np = fx_param_count(s->print_type), pages = (np + 2) / 3;
    if (pages < 1) pages = 1;
    if (in->shift && (input_down(in, IN_B2) || input_down(in, IN_B3))) { // <PAGE  PAGE>
        if (pages > 1) s->print_page = (s->print_page + (input_down(in, IN_B3) ? 1 : pages - 1)) % pages, knobs_free(s);
    } else {
        if (input_down(in, IN_B2)) print_preview(s, u);
        if (input_down(in, IN_B3)) print_now(s, u);
    }
    s->print_page = clamp(s->print_page, 0, pages - 1);
    int base = s->print_page * 3, nk = np - base < 3 ? np - base : 3;
    // The fields: CATEGORY, EFFECT, the page's K rows, TAIL, PAD (a K row not on this page skipped).
    int list[P_FIELDS], n = 0, at = 0;
    list[n++] = P_CAT, list[n++] = P_FX;
    for (int k = 0; k < nk; k++) list[n++] = P_1 + k;
    list[n++] = P_TAIL, list[n++] = P_PAD;
    while (at < n && list[at] != s->cursor_print) at++;
    if (at == n) at = 1, s->cursor_print = P_FX;
    int moves = os_wheel_moves(s, in);
    if (moves) at = ((at + moves) % n + n) % n, s->cursor_print = list[at];
    int d = os_wheel_value(s, in) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
    int t = s->print_type;
    // CATEGORY only picks where EFFECT looks; away from the two it shows the effect's own.
    if (s->cursor_print != P_CAT && s->cursor_print != P_FX) s->print_cat = ecat_of(t);
    int cat = s->print_cat = clamp(s->print_cat, ECAT_LO, ECATS - 1);
    if (d) switch (s->cursor_print) {
        case P_CAT: s->print_cat = clamp(cat + d, ECAT_LO, ECATS - 1); break; // the effect stays
        case P_FX: { // within the category shown: from the effect if one of them, else its first
            int nt = ecat_of(t) != cat ? ecat_first(cat) : ecat_step(t, d, cat);
            if (nt > FX_OFF && nt != t) print_set_type(s, nt);
            break;
        }
        case P_1: case P_2: case P_3: {
            int k = base + s->cursor_print - P_1;
            if (fx_is_asr(t) && k == 0) fx_asr_variation(t, fx_param_clamp(t, 0, s->print_p[0] + d), s->print_p);
            s->print_p[k] = fx_param_clamp(t, k, s->print_p[k] + d);
            break;
        }
        case P_TAIL: s->print_tail = clamp(s->print_tail + d * (s->print_tail >= 20 ? 5 : 1), 0, PRINT_TAIL_MAX); break;
        case P_PAD: s->selected = clamp(s->selected + d, 0, OS_PADS - 1); break;
        }
    t = s->print_type, np = fx_param_count(t), pages = (np + 2) / 3;
    if (pages < 1) pages = 1;
    s->print_page = clamp(s->print_page, 0, pages - 1), base = s->print_page * 3, nk = np - base < 3 ? np - base : 3;
    if (nk > 0) { // K1-K3: this page's controls
        int p[3] = {0, 0, 0}, was[3];
        for (int k = 0; k < nk; k++) was[k] = p[k] = fx_param_to127(t, base + k, s->print_p[base + k]);
        int k = knob_params(s, in, p);
        if (k >= 0 && k < nk) {
            for (int j = 0; j < nk; j++)
                if (p[j] != was[j]) {
                    int v = fx_param_from127(t, base + j, p[j]);
                    if (fx_is_asr(t) && base + j == 0) fx_asr_variation(t, v, s->print_p);
                    s->print_p[base + j] = v;
                }
            s->cursor_print = P_1 + k;
        }
    }
    if (in->fader_moved && s->cursor_print >= P_1 && s->cursor_print - P_1 < nk) { // the slider: the control under the cursor
        int k = base + s->cursor_print - P_1, v = fx_param_from127(t, k, in->fader);
        if (fx_is_asr(t) && k == 0) fx_asr_variation(t, v, s->print_p);
        s->print_p[k] = v;
    }

    // Drawn as the Effects page: small letters for the page's words, the ASR-10's for what is set.
    char v[48];
    if (in->shift) {
        if (pages > 1) key_cap(u, 9, "PAGE <"), key_cap(u, 19, "PAGE >");
    } else {
        key_cap(u, 0, "EXIT"), key_cap(u, 9, "PLAY"), key_cap(u, 19, "PRINT");
    }
    { // the title on a rule
        const char *title = "PRINT EFFECTS";
        int w = (int)strlen(title) * SMALL_W, x = LCD_X + (LCD_COLS * CELL_W - w) / 2;
        hline(u, LCD_X, 22, x - 6 - LCD_X);
        hline(u, x + w + 5, 22, LCD_X + LCD_COLS * CELL_W - (x + w + 5));
        small(u, x, 18, title);
    }
    int y = 34;
    small(u, col_x(0), y + 4, "CATEGORY");
    field_y(u, 4, y, ecat_name(s->print_cat), s->cursor_print == P_CAT);
    y += 18;
    small(u, col_x(0), y + 4, "EFFECT");
    snprintf(v, sizeof v, "%.20s", fx_name(t));
    field_y(u, 4, y, v, s->cursor_print == P_FX);
    y += 24;
    small(u, col_x(0), y, "CONTROLS");
    if (pages > 1) snprintf(v, sizeof v, "PAGE %d/%d", s->print_page + 1, pages), small_right(u, y, v);
    y += 9;
    hline(u, LCD_X, y, LCD_COLS * CELL_W);
    y += 4;
    for (int k = 0; k < nk; k++, y += 17) {
        int i = base + k, var = fx_is_asr(t) && i == 0;
        snprintf(v, sizeof v, "K%d", k + 1);
        small(u, col_x(0), y + 4, v);
        snprintf(v, sizeof v, "%s=", fx_param_name(t, i));
        for (char *c = v; *c; c++) *c = (char)toupper((unsigned char)*c);
        text_y(u, 1, y, v);
        char pv[32];
        fx_param_text(t, i, s->print_p[i], tempo(s), pv, sizeof pv);
        for (char *c = pv; *c; c++) *c = (char)toupper((unsigned char)*c);
        int col = 1 + (int)strlen(v);
        if (!var && col < 12) col = 12;
        pv[LCD_COLS - col - 2 > 0 ? LCD_COLS - col - 2 : 0] = 0;
        field_y(u, col, y, pv, s->cursor_print == P_1 + k);
    }
    y = 3 * CELL_H + 98; // under three rows, however many this page has
    hline(u, LCD_X, y, LCD_COLS * CELL_W);
    y += 6;
    small(u, col_x(0), y + 4, "TAIL");
    if (s->print_tail) {
        snprintf(v, sizeof v, "%d.%dS", s->print_tail / 10, s->print_tail % 10);
    } else {
        struct fx f = {.type = t, .bpm = tempo(s)};
        for (int i = 0; i < FX_PARAMS; i++) f.p[i] = s->print_p[i];
        double ts = fx_tail_seconds(&f);
        snprintf(v, sizeof v, "AUTO (%.1fS)", ts);
    }
    field_y(u, 4, y, v, s->cursor_print == P_TAIL);
    y += 18;
    small(u, col_x(0), y + 4, "PAD");
    const struct os_pad *p = &s->pads[s->selected];
    snprintf(v, sizeof v, "%c%02d %.15s", 'A' + s->selected / 16, s->selected % 16 + 1, p->s ? p->name : "(EMPTY)");
    for (char *c = v; *c; c++) *c = (char)toupper((unsigned char)*c);
    field_y(u, 4, y, v, s->cursor_print == P_PAD);
}

// ---- Input Effects ----

// Each kind of chain keeps its effects in fixed places, so one left out of a preset can be put
// in later where it belongs, without moving the rest.
enum { G_GATE, G_COMP, G_WAH, G_OD, G_AMP, G_EQ, G_MOD, G_TIME, G_SPKR };   // guitar and bass
enum { K_EQ, K_COMP, K_WAH, K_OD, K_MOD, K_TIME };                        // keyboard
enum { T_GUITAR, T_BASS, T_KEYS, T_OTHER, T_MIX, T_COUNT };
static const char *const TYPE_NAMES[T_COUNT] = {"GUITAR", "BASS", "KEYBOARD", "OTHER", "MIX"};

// Speaker cabinets, as the Cab control's values.
#define CAB_1X12 0
#define CAB_2X12 40
#define CAB_4X10 80
#define CAB_4X12 110

struct slot_preset {
    int type, p[3];
};
// Levels: each effect sits near unity gain at its defaults, so these set the sound, not the
// volume. Drives stay light to medium; reverbs and delays sit behind the playing.
static const struct {
    int kind;
    const char *name;
    struct slot_preset slot[FX_SLOTS];
} PRESETS[] = {
    {T_GUITAR, "EMPTY", {{0}}},
    {T_GUITAR, "SPARKLE CLEAN", // a blackface clean: bright, open, a little room
     {[G_AMP] = {FX_BASSMAN, {30, 72, 45}}, [G_TIME] = {FX_ROOM, {45, 70, 20}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 72, 64}}}},
    {T_GUITAR, "CLEAN CHORUS", // compressed and wide, Juno I, a plate behind it
     {[G_COMP] = {FX_CS3, {45, 30, 70}}, [G_AMP] = {FX_BASSMAN, {28, 68, 40}}, [G_MOD] = {FX_JUNO, {0, 90, 50}},
      [G_TIME] = {FX_PLATE, {55, 85, 22}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 70, 64}}}},
    {T_GUITAR, "SURF", // drippy spring, bright amp, 4x10
     {[G_AMP] = {FX_BASSMAN, {32, 85, 60}}, [G_TIME] = {FX_SPRING, {100, 85, 55}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X10, 75, 64}}}},
    {T_GUITAR, "TREM SPRING", // amp tremolo at a slow sway, spring under it
     {[G_AMP] = {FX_BASSMAN, {30, 64, 45}}, [G_MOD] = {FX_RHODES, {48, 55, 0}}, [G_TIME] = {FX_SPRING, {75, 70, 35}},
      [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 64, 64}}}},
    {T_GUITAR, "VIBE DRIVE", // a touch of drive into a slow throbbing vibe
     {[G_GATE] = {FX_GATE, {32, 40, 100}}, [G_OD] = {FX_OD1, {35, 70, 127}}, [G_AMP] = {FX_BASSMAN, {35, 60, 50}},
      [G_MOD] = {FX_UNIVIBE, {38, 85, 0}}, [G_TIME] = {FX_ROOM, {40, 70, 18}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 60, 64}}}},
    {T_GUITAR, "FUNK AUTO-WAH", // squashed, quacking with the picking, dry
     {[G_COMP] = {FX_DYNACOMP, {65, 60, 10}}, [G_WAH] = {FX_AUTOWAH, {75, 80, 60}}, [G_AMP] = {FX_BASSMAN, {25, 70, 40}},
      [G_TIME] = {FX_ROOM, {35, 80, 15}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 70, 64}}}},
    {T_GUITAR, "WAH PEDAL", // the wah on the mod wheel or the slider, into a pushed amp
     {[G_GATE] = {FX_GATE, {34, 40, 110}}, [G_WAH] = {FX_WAH, {64, 64, 64}}, [G_OD] = {FX_OD1, {50, 70, 127}},
      [G_AMP] = {FX_BASSMAN, {40, 60, 50}}, [G_TIME] = {FX_ROOM, {40, 70, 18}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 64, 64}}}},
    {T_GUITAR, "CHIME", // a clean boost into a top-boost amp, dotted-eighth echoes
     {[G_OD] = {FX_KLON, {20, 72, 70}}, [G_AMP] = {FX_AC30, {35, 40, 80}}, [G_TIME] = {FX_DDL, {104, 30, 22}},
      [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 70, 64}}}},
    {T_GUITAR, "EDGE OF BREAKUP", // clean when soft, breaking up when dug in
     {[G_OD] = {FX_KLON, {35, 64, 70}}, [G_AMP] = {FX_AC30, {50, 45, 80}}, [G_TIME] = {FX_PLATE, {55, 80, 20}},
      [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 64, 64}}}},
    {T_GUITAR, "BLUES OD", // an OD-1 into a tweed, a short tape slap
     {[G_GATE] = {FX_GATE, {30, 40, 100}}, [G_OD] = {FX_OD1, {50, 70, 127}}, [G_AMP] = {FX_BASSMAN, {40, 58, 55}},
      [G_TIME] = {FX_TAPE, {45, 30, 25}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X10, 64, 64}}}},
    {T_GUITAR, "BRIT CRUNCH", // medium gain, a closed 4x12
     {[G_GATE] = {FX_GATE, {36, 40, 110}}, [G_OD] = {FX_OD1, {60, 70, 127}}, [G_AMP] = {FX_AC30, {55, 45, 75}},
      [G_TIME] = {FX_ROOM, {40, 70, 18}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 64, 64}}}},
    {T_GUITAR, "PHASE 90", // a slow Phase 90 swirl over a warm amp
     {[G_AMP] = {FX_BASSMAN, {38, 60, 50}}, [G_MOD] = {FX_MXR_PH, {30, 100, 64}}, [G_TIME] = {FX_ROOM, {40, 70, 18}},
      [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 64, 64}}}},
    {T_GUITAR, "AMBIENT CLEAN", // Juno II and a long hall: chords that float
     {[G_COMP] = {FX_CS3, {55, 40, 60}}, [G_AMP] = {FX_BASSMAN, {25, 64, 40}}, [G_MOD] = {FX_JUNO, {64, 80, 45}},
      [G_TIME] = {FX_MPC_HALL, {100, 55, 40}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 64, 64}}}},
    // Jazz: the amp barely working, the top rolled off, the mic off the cone's axis.
    {T_GUITAR, "JAZZ CLEAN",
     {[G_AMP] = {FX_BASSMAN, {18, 40, 20}}, [G_EQ] = {FX_EQ3, {70, 64, 45}}, [G_TIME] = {FX_ROOM, {45, 55, 18}},
      [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 40, 64}}}},
    {T_GUITAR, "JAZZ CHORUS",
     {[G_COMP] = {FX_CS3, {35, 50, 50}}, [G_AMP] = {FX_BASSMAN, {18, 45, 20}}, [G_EQ] = {FX_EQ3, {68, 64, 48}},
      [G_MOD] = {FX_JUNO, {0, 60, 35}}, [G_TIME] = {FX_PLATE, {55, 65, 20}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 45, 64}}}},
    {T_GUITAR, "JAZZ ECHO",
     {[G_AMP] = {FX_BASSMAN, {18, 45, 20}}, [G_EQ] = {FX_EQ3, {68, 62, 46}}, [G_TIME] = {FX_ANALOG, {50, 25, 18}},
      [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 45, 64}}}},
    {T_GUITAR, "JAZZ BALLAD",
     {[G_COMP] = {FX_CS3, {45, 60, 50}}, [G_AMP] = {FX_BASSMAN, {18, 45, 20}}, [G_EQ] = {FX_EQ3, {66, 64, 50}},
      [G_TIME] = {FX_MPC_HALL, {75, 50, 28}}, [G_SPKR] = {FX_SPEAKER, {CAB_1X12, 50, 64}}}},

    {T_BASS, "EMPTY", {{0}}},
    {T_BASS, "DI", // straight into the desk: a compressor and EQ only
     {[G_COMP] = {FX_CS3, {55, 30, 64}}, [G_EQ] = {FX_EQ3, {70, 58, 66}}}},
    {T_BASS, "AMP", // a tweed with a 4x10, warm
     {[G_COMP] = {FX_CS3, {45, 40, 64}}, [G_AMP] = {FX_BASSMAN, {30, 50, 30}}, [G_EQ] = {FX_EQ3, {68, 64, 60}},
      [G_SPKR] = {FX_SPEAKER, {CAB_4X10, 50, 64}}}},
    {T_BASS, "FUNK", // squashed, an envelope filter on the attack
     {[G_COMP] = {FX_DYNACOMP, {60, 60, 15}}, [G_WAH] = {FX_AUTOWAH, {65, 60, 55}}, [G_EQ] = {FX_EQ3, {70, 60, 68}}}},

    {T_KEYS, "EMPTY", {{0}}},
    {T_KEYS, "RHODES TREM", // the Suitcase's stereo pan
     {[K_EQ] = {FX_EQ3, {68, 62, 60}}, [K_MOD] = {FX_RHODES, {52, 60, 127}}, [K_TIME] = {FX_ROOM, {45, 75, 20}}}},
    {T_KEYS, "RHODES CHORUS",
     {[K_EQ] = {FX_EQ3, {68, 64, 58}}, [K_MOD] = {FX_JUNO, {0, 75, 45}}, [K_TIME] = {FX_PLATE, {55, 75, 22}}}},
    {T_KEYS, "RHODES PHASE", // a Small Stone, slow
     {[K_EQ] = {FX_EQ3, {66, 64, 60}}, [K_MOD] = {FX_SMALLSTONE, {20, 80, 55}}, [K_TIME] = {FX_PLATE, {55, 80, 22}}}},
    {T_KEYS, "WURLI", // a little bark, a gentle trem, spring
     {[K_EQ] = {FX_EQ3, {66, 68, 62}}, [K_OD] = {FX_OD1, {25, 70, 70}}, [K_MOD] = {FX_RHODES, {45, 40, 0}},
      [K_TIME] = {FX_SPRING, {60, 70, 25}}}},
    {T_KEYS, "ORGAN VIBE", // a light drive and a vibe spinning fast
     {[K_OD] = {FX_OD1, {30, 70, 80}}, [K_MOD] = {FX_UNIVIBE, {65, 75, 0}}, [K_TIME] = {FX_ROOM, {40, 70, 18}}}},
    {T_KEYS, "CLAV", // compressed, an auto-wah on every note
     {[K_EQ] = {FX_EQ3, {60, 66, 70}}, [K_COMP] = {FX_DYNACOMP, {55, 60, 10}}, [K_WAH] = {FX_AUTOWAH, {80, 80, 55}},
      [K_TIME] = {FX_ROOM, {30, 80, 12}}}},
    {T_KEYS, "JUNO PAD", {[K_MOD] = {FX_JUNO, {127, 85, 64}}, [K_TIME] = {FX_MPC_HALL, {90, 55, 35}}}},
    {T_KEYS, "STRINGS", // string machine through a slow phaser
     {[K_MOD] = {FX_DP4, {15, 85, 60}}, [K_TIME] = {FX_MPC_HALL, {85, 65, 32}}}},
    {T_KEYS, "DUB", {[K_EQ] = {FX_EQ3, {64, 70, 56}}, [K_TIME] = {FX_DUB, {103, 75, 35}}}},
    {T_KEYS, "JAZZ RHODES",
     {[K_EQ] = {FX_EQ3, {68, 62, 56}}, [K_COMP] = {FX_CS3, {35, 40, 60}}, [K_MOD] = {FX_JUNO, {0, 70, 25}},
      [K_TIME] = {FX_ROOM, {45, 65, 18}}}},
    {T_KEYS, "JAZZ TREM",
     {[K_EQ] = {FX_EQ3, {66, 64, 58}}, [K_MOD] = {FX_RHODES, {40, 30, 127}}, [K_TIME] = {FX_PLATE, {50, 70, 20}}}},
    {T_KEYS, "JAZZ ORGAN",
     {[K_OD] = {FX_OD1, {20, 70, 50}}, [K_MOD] = {FX_UNIVIBE, {50, 70, 0}}, [K_TIME] = {FX_ROOM, {40, 65, 18}}}},
    {T_KEYS, "JAZZ BALLAD",
     {[K_EQ] = {FX_EQ3, {70, 60, 54}}, [K_COMP] = {FX_CS3, {40, 40, 60}}, [K_TIME] = {FX_MPC_HALL, {75, 50, 28}}}},

    {T_OTHER, "EMPTY", {{0}}},
    {T_OTHER, "VOCAL", {{FX_GATE, {30, 50, 90}}, {FX_CS3, {55, 25, 70}}, {FX_EQ3, {58, 66, 70}}, {FX_PLATE, {55, 85, 25}}}},
    {T_OTHER, "SYNTH WIDE", {{FX_JUNO, {64, 90, 64}}, {FX_PINGPONG, {93, 45, 30}}}},
    {T_OTHER, "DRUM ROOM", {{FX_DYNACOMP, {50, 64, 40}}, {FX_EQ3, {70, 60, 66}}, {FX_ROOM, {40, 80, 25}}}},

    // MIX: for Track/Mixer, where each effect is a send of its own, so these are nine side by
    // side, not a chain. Reverbs and delays are all effect (Mix up full): the send sets how
    // much. Compressors and drives come back whole, for parallel squash and grit.
    {T_MIX, "USER TEMPLATE", {{0}}}, // blank: nine sends to build your own, then save as TRACK FX
    {T_MIX, "STUDIO",
     {{FX_ROOM, {45, 75, 127}}, {FX_PLATE, {65, 85, 127}}, {FX_MPC_HALL, {85, 60, 127}}, {FX_DDL, {104, 35, 127}},
      {FX_TAPE, {109, 40, 30}}, {FX_JUNO, {0, 90, 127}}, {FX_CS3, {100, 10, 64}}, {FX_OD1, {60, 70, 127}},
      {FX_VINYL, {60, 15, 15}}}},
    {T_MIX, "HIP-HOP",
     {{FX_ROOM, {35, 70, 127}}, {FX_PLATE, {55, 80, 127}}, {FX_SPRING, {60, 65, 127}}, {FX_TAPE, {93, 35, 25}},
      {FX_DUB, {119, 70, 127}}, {FX_VINYL, {70, 30, 25}}, {FX_CS3, {100, 5, 70}}, {FX_JUNO, {64, 85, 127}},
      {FX_GATED, {50, 80, 127}}}},
    {T_MIX, "DUB",
     {{FX_SPRING, {85, 75, 127}}, {FX_DUB, {119, 85, 127}}, {FX_TAPE, {104, 60, 40}}, {FX_ANALOG, {93, 55, 127}},
      {FX_ROOM, {40, 70, 127}}, {FX_DP4, {20, 90, 70}}, {FX_FLANGER, {15, 80, 95}}, {FX_PLATE, {70, 70, 127}}}},
    {T_MIX, "AMBIENT",
     {{FX_MPC_HALL, {127, 50, 127}}, {FX_PLATE, {90, 70, 127}}, {FX_PINGPONG, {109, 65, 127}}, {FX_TAPE, {109, 55, 50}},
      {FX_JUNO, {127, 70, 127}}, {FX_SMALLSTONE, {15, 80, 127}}, {FX_ROOM, {50, 60, 127}}}},
    {T_MIX, "LO-FI",
     {{FX_VINYL, {80, 60, 40}}, {FX_ROOM, {30, 40, 127}}, {FX_TAPE, {93, 40, 80}}, {FX_SPRING, {60, 55, 127}},
      {FX_OD1, {70, 50, 127}}, {FX_EQ_808, {64, 30, 90}}}},
    // Added later, at the end so saved preset numbers stay valid; each shows in its Category.
    {T_GUITAR, "VOX CLEAN", // a top-boost amp just under breakup, 2x12 Blues, a little room
     {[G_AMP] = {FX_AC30, {28, 35, 80}}, [G_TIME] = {FX_ROOM, {40, 75, 16}}, [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 70, 64}}}},
    {T_GUITAR, "VOX JANGLE", // compressed and bright for chiming chords, a short plate
     {[G_COMP] = {FX_CS3, {55, 25, 80}}, [G_AMP] = {FX_AC30, {35, 25, 80}}, [G_TIME] = {FX_PLATE, {50, 90, 18}},
      [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 80, 64}}}},
    {T_GUITAR, "VOX CRUNCH", // a Klon pushing the top-boost amp into crunch
     {[G_GATE] = {FX_GATE, {34, 40, 110}}, [G_OD] = {FX_KLON, {45, 60, 70}}, [G_AMP] = {FX_AC30, {65, 40, 75}},
      [G_TIME] = {FX_ROOM, {40, 70, 16}}, [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 64, 64}}}},
    {T_GUITAR, "TWEED CRUNCH", // the tweed turned up on its own, 4x10, a tape slap
     {[G_AMP] = {FX_BASSMAN, {70, 55, 60}}, [G_TIME] = {FX_TAPE, {40, 25, 20}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X10, 64, 64}}}},
    {T_GUITAR, "CRUNCH RHYTHM", // an OD-1 into a warm amp and a closed 4x12, tight and dry
     {[G_GATE] = {FX_GATE, {36, 40, 110}}, [G_OD] = {FX_OD1, {55, 65, 127}}, [G_AMP] = {FX_BASSMAN, {50, 55, 55}},
      [G_TIME] = {FX_ROOM, {35, 70, 14}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 60, 64}}}},
    {T_GUITAR, "HOT CRUNCH", // a DS-1 at low gain into the top-boost amp: more bite
     {[G_GATE] = {FX_GATE, {38, 40, 110}}, [G_OD] = {FX_DS1, {45, 55, 60}}, [G_AMP] = {FX_AC30, {55, 45, 70}},
      [G_TIME] = {FX_ROOM, {35, 70, 14}}, [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 64, 64}}}},
    {T_GUITAR, "PLEXI", // the JTM45 turned up, a closed 4x12 of Greenbacks, a little room
     {[G_GATE] = {FX_GATE, {36, 40, 110}}, [G_AMP] = {FX_JTM45, {70, 60, 55}}, [G_TIME] = {FX_ROOM, {40, 70, 15}},
      [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 64, 64}}}},
    {T_GUITAR, "JC CLEAN", // the solid-state clean with its chorus, bright, a plate behind
     {[G_COMP] = {FX_CS3, {45, 30, 70}}, [G_AMP] = {FX_JC, {55, 70, 64}}, [G_TIME] = {FX_PLATE, {50, 85, 16}}}},
    {T_GUITAR, "FUZZ FACE", // the fuzz into a clean-ish JTM45: thick, spitting when dug in
     {[G_OD] = {FX_FUZZ, {90, 64, 64}}, [G_AMP] = {FX_JTM45, {30, 55, 45}}, [G_TIME] = {FX_ROOM, {40, 70, 15}},
      [G_SPKR] = {FX_SPEAKER, {CAB_4X12, 60, 64}}}},
    {T_GUITAR, "DC30 DRIVE", // the class A amp pushed, 2x12, a short echo
     {[G_GATE] = {FX_GATE, {34, 40, 110}}, [G_AMP] = {FX_DC30, {70, 70, 35}}, [G_TIME] = {FX_DDL, {50, 20, 15}},
      [G_SPKR] = {FX_SPEAKER, {CAB_2X12, 64, 64}}}},
    {T_BASS, "JAMERSON", // a P-bass with flatwounds and a foam mute into a B-15: round, dark and short
     {[G_COMP] = {FX_CS3, {40, 40, 40}}, [G_AMP] = {FX_B15, {76, 40, 55}}, [G_EQ] = {FX_EQ3, {66, 66, 46}}}},
    {T_KEYS, "MFC42 SWEEP", // the filter swept slowly by its LFO, resonance up
     {[K_MOD] = {FX_MFC42, {45, 70, 115}}, [K_TIME] = {FX_ROOM, {45, 70, 18}}}},
};
#define NPRESETS ((int)(sizeof PRESETS / sizeof PRESETS[0]))

int infx_presets(void) {
    return NPRESETS;
}

const char *infx_preset_name(int i) {
    return i >= 0 && i < NPRESETS ? PRESETS[i].name : "";
}

int infx_preset_kind(int i) {
    return i >= 0 && i < NPRESETS ? PRESETS[i].kind : 0;
}

static int first_of_kind(int kind) {
    for (int i = 0; i < NPRESETS; i++)
        if (PRESETS[i].kind == kind) return i;
    return 0;
}

// A chain has one reverb and one delay at most: a type is blocked from a slot while another
// slot has one of its kind. Track/Mixer's nine sends are side by side, so there it is free.
static int blocked(const struct os *s, int slot, int type) {
    int c = fx_cat_classic(type); // the ASR-10 effects: no limit
    if (type == FX_OFF || (c != FXC_REVERB && c != FXC_DELAY) || s->infx_mode == FXM_TRACK) return 0;
    for (int i = 0; i < FX_SLOTS; i++) {
        int t = atomic_load((atomic_int *)&s->fx.type[i]);
        if (i != slot && t != FX_OFF && fx_cat_classic(t) == c) return 1;
    }
    return 0;
}

// p: the controls (3 for ours, fx_param_count for an ASR-10 effect), or 0 for its defaults
static void slot_set(struct os *s, int i, int type, const int *p) {
    int np = p ? (fx_is_asr(type) ? fx_param_count(type) : 3) : 0;
    for (int k = 0; k < FX_PARAMS; k++) atomic_store(&s->fx.p[i][k], k < np ? p[k] : fx_param_default(type, k));
    atomic_store(&s->fx.type[i], type);
}

static int64_t now_ms(const struct ui *u) {
    if (u->now_ms) return u->now_ms;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void changed(struct os *s, const struct ui *u) {
    s->fx_save_at = now_ms(u) + SAVE_DELAY_MS;
}

static int chain_empty(const struct os *s) {
    for (int i = 0; i < FX_SLOTS; i++)
        if (atomic_load((atomic_int *)&s->fx.type[i]) != FX_OFF) return 0;
    return 1;
}

// A preset; one with effects in it turns the effects on.
void infx_load_preset(struct os *s, int i) {
    if (i < 0 || i >= NPRESETS) return;
    for (int k = 0; k < FX_SLOTS; k++) slot_set(s, k, PRESETS[i].slot[k].type, PRESETS[i].slot[k].p);
    s->infx_preset = i;
    s->infx_kind = PRESETS[i].kind;
    s->infx_edited = 0;
    if (!chain_empty(s)) atomic_store(&s->fx.on, 1);
    knobs_free(s);
}

// The chain in use kept in its mode's place, and another mode's put in use.
static void keep_config(struct os *s) {
    struct fx_config *c = &s->fx_cfg[s->infx_mode];
    for (int i = 0; i < FX_SLOTS; i++) {
        c->type[i] = atomic_load(&s->fx.type[i]);
        for (int k = 0; k < FX_PARAMS; k++) c->p[i][k] = atomic_load(&s->fx.p[i][k]);
    }
    c->kind = s->infx_kind, c->preset = s->infx_preset, c->edited = s->infx_edited;
}

static void use_config(struct os *s, int mode) {
    const struct fx_config *c = &s->fx_cfg[mode];
    for (int i = 0; i < FX_SLOTS; i++) slot_set(s, i, c->type[i], c->p[i]);
    s->infx_kind = c->kind, s->infx_preset = c->preset, s->infx_edited = c->edited;
    s->infx_mode = mode;
    atomic_store(&s->fx.mode, mode);
}

static void set_mode(struct os *s, int mode) {
    if (mode == s->infx_mode) return;
    keep_config(s);
    use_config(s, mode);
    if (mode == FXM_PAD) s->infx_pad = s->selected % OS_PADS; // the pad selected now
    atomic_store(&s->fx.on, 1);
    knobs_free(s);
}

void fx_insert_hook(void *ctx, struct engine *e, int track, float *buf, int frames) {
    (void)e;
    fx_inserts_process(ctx, track, buf, frames);
}

void fx_engine_hook(void *ctx, struct engine *e, float *out, int frames) {
    float *buses[FX_SLOTS + 1];
    for (int i = 0; i <= FX_SLOTS; i++) buses[i] = e->fxbus[i];
    fx_chain_buses(ctx, buses, out, frames);
}

void fx_pages_init(struct os *s) {
    fx_chain_init(&s->fx);
    s->rec.fx = &s->fx;
    print_set_type(s, fx_has_asr() ? FX_A_HALL : FX_MPC_HALL); // the ASR-10's first
    s->infx_slot = G_AMP;
    for (int m = 0; m < FXM_COUNT; m++) { // each mode starts empty, on its own presets
        s->fx_cfg[m].kind = m == FXM_TRACK ? T_MIX : m == FXM_PAD ? T_KEYS : T_GUITAR;
        s->fx_cfg[m].preset = first_of_kind(s->fx_cfg[m].kind);
    }
    s->infx_kind = s->fx_cfg[FXM_INPUT].kind, s->infx_preset = s->fx_cfg[FXM_INPUT].preset;
    fx_inserts_init(&s->ins);
    rack_init(s);
    if (s->engine) {
        s->engine->fx_hook = fx_engine_hook;
        s->engine->fx_ctx = &s->fx;
        s->engine->insert_hook = fx_insert_hook;
        s->engine->insert_ctx = &s->ins;
    }
}

// Power-on: Input Effects off and as new, whatever was used last or came with the autoload
// project: every Type's chain empty on its blank first preset, Type INPUT.
void infx_power_on(struct os *s) {
    for (int m = 0; m < FXM_COUNT; m++) {
        struct fx_config *c = &s->fx_cfg[m];
        memset(c->type, 0, sizeof c->type);
        memset(c->p, 0, sizeof c->p);
        c->kind = m == FXM_TRACK ? T_MIX : m == FXM_PAD ? T_KEYS : T_GUITAR;
        c->preset = first_of_kind(c->kind), c->edited = 0;
    }
    s->infx_mode = -1; // so INPUT is taken up afresh
    use_config(s, FXM_INPUT);
    atomic_store(&s->fx.on, 0);
}

enum { I_TYPE, I_ON, I_INPUT, I_GAIN, I_BRIGHT, I_CAT, I_PRESET, I_FX, I_1, I_2, I_3, I_FIELDS };

void infx_cursor_effect(struct os *s) {
    s->cursor_infx = I_FX;
}

void infx_open(struct os *s) {
    if (s->screen != OS_INFX && s->screen != OS_PRINT) s->infx_return = s->screen;
    s->screen = OS_INFX;
    s->cursor_infx = I_FX;
    knobs_free(s);
}

// The Input Effects input for the hardware's input: the mic, USB, or the line as chosen here.
static int infx_input_of(const struct os *s) {
    return s->input_src == INPUT_MIC ? FXIN_MIC : s->input_src == INPUT_USB ? FXIN_USB : s->input_src == INPUT_INST ? FXIN_INST
                                                                                                                    : s->infx_line;
}

// The Input select follows a change of LINE/MIC/USB made on the record pages. Also, each frame:
// the engine told whether the sends work and which pad the chain is on.
void infx_follow_input(struct os *s) {
    int in = atomic_load(&s->fx.input);
    int want = infx_input_of(s);
    if (in != want) atomic_store(&s->fx.input, want);
    atomic_store(&s->fx.inst, s->input_src == INPUT_INST); // the instrument stage, with its settings
    atomic_store(&s->fx.inst_gain, s->inst_gain);
    atomic_store(&s->fx.inst_bright, s->inst_bright);
    int on = atomic_load(&s->fx.on);
    atomic_store(&s->rack.on, s->fx_routing == ROUTE_RACK);
    if (s->engine) {
        atomic_store_explicit(&s->engine->sends_on, s->fx_routing == ROUTE_RACK || (on && s->infx_mode == FXM_TRACK), memory_order_relaxed);
        atomic_store_explicit(&s->engine->fx_pad, s->infx_mode == FXM_PAD ? os_pad_slot(s, s->infx_pad) : -1,
                              memory_order_relaxed);
    }
}

static int read_ints(const char *p, int *v, int max) {
    int n = 0;
    while (n < max && *p) {
        char *end;
        long x = strtol(p, &end, 10);
        if (end == p) break;
        v[n++] = (int)x;
        if (*end != ',') break;
        p = end + 1;
    }
    return n;
}

#define CFG_INTS (3 + FX_SLOTS * 4)

void infx_save_line(const struct os *s, char *b, size_t n) {
    struct os *w = (struct os *)s;
    keep_config(w); // what is in use, into its place first
    int at = snprintf(b, n, "3,%d,%d,%d,%d", atomic_load(&w->fx.on), s->infx_mode, s->infx_line, s->infx_pad);
    for (int m = 0; m < FXM_COUNT; m++) {
        const struct fx_config *c = &s->fx_cfg[m];
        if (at > 0 && (size_t)at < n) at += snprintf(b + at, n - at, ",%d,%d,%d", c->kind, c->preset, c->edited);
        for (int i = 0; i < FX_SLOTS && at > 0 && (size_t)at < n; i++)
            at += snprintf(b + at, n - at, ",%d,%d,%d,%d", c->type[i], c->p[i][0], c->p[i][1], c->p[i][2]);
    }
    // 3: after them, an ASR-10 effect's other controls, in mode and slot order
    for (int m = 0; m < FXM_COUNT; m++)
        for (int i = 0; i < FX_SLOTS; i++) {
            const struct fx_config *c = &s->fx_cfg[m];
            for (int k = 3; k < fx_param_count(c->type[i]) && at > 0 && (size_t)at < n; k++)
                at += snprintf(b + at, n - at, ",%d", c->p[i][k]);
        }
}

static void read_config(struct fx_config *c, const int *v) {
    c->kind = clamp(v[0], 0, T_COUNT - 1);
    c->preset = clamp(v[1], 0, NPRESETS - 1);
    if (PRESETS[c->preset].kind != c->kind) c->preset = first_of_kind(c->kind);
    c->edited = v[2] != 0;
    for (int i = 0; i < FX_SLOTS; i++) {
        const int *q = v + 3 + i * 4;
        c->type[i] = fx_known(q[0]) ? q[0] : FX_OFF;
        for (int k = 0; k < FX_PARAMS; k++) c->p[i][k] = k < 3 ? fx_param_clamp(c->type[i], k, q[1 + k]) : fx_param_default(c->type[i], k);
    }
}

void infx_load_line(struct os *s, const char *line) {
    int v[5 + FXM_COUNT * CFG_INTS + FXM_COUNT * FX_SLOTS * FX_PARAMS], n = read_ints(line, v, (int)(sizeof v / sizeof v[0]));
    if (n == 5 + FX_SLOTS * 4) { // saved before the modes: one chain, the input's
        int old[CFG_INTS] = {v[1], v[2], v[3]};
        memcpy(old + 3, v + 5, sizeof(int) * FX_SLOTS * 4);
        read_config(&s->fx_cfg[FXM_INPUT], old);
        s->infx_line = clamp(v[4], FXIN_MONO_L, FXIN_STEREO);
        s->infx_mode = -1; // nothing in use yet: nothing to keep
        use_config(s, FXM_INPUT);
        atomic_store(&s->fx.on, v[0] != 0);
    } else if ((n == 5 + FXM_COUNT * CFG_INTS && v[0] == 2) || (n >= 5 + FXM_COUNT * CFG_INTS && v[0] == 3)) {
        for (int m = 0; m < FXM_COUNT; m++) read_config(&s->fx_cfg[m], v + 5 + m * CFG_INTS);
        for (int m = 0, at = 5 + FXM_COUNT * CFG_INTS; m < FXM_COUNT; m++) // an ASR-10 effect's other controls
            for (int i = 0; i < FX_SLOTS; i++) {
                struct fx_config *c = &s->fx_cfg[m];
                for (int k = 3; k < fx_param_count(c->type[i]) && at < n; k++) c->p[i][k] = fx_param_clamp(c->type[i], k, v[at++]);
            }
        s->infx_line = clamp(v[3], FXIN_MONO_L, FXIN_STEREO);
        s->infx_pad = clamp(v[4], 0, OS_PADS - 1);
        s->infx_mode = -1;
        use_config(s, clamp(v[2], 0, FXM_COUNT - 1));
        atomic_store(&s->fx.on, v[1] != 0);
    } else {
        return;
    }
    for (int i = 0; i < FX_SLOTS; i++) // a second reverb or delay where the rule holds
        if (blocked(s, i, atomic_load(&s->fx.type[i]))) slot_set(s, i, FX_OFF, 0);
    atomic_store(&s->fx.input, infx_input_of(s));
}

// The wah's pedal, from the mod wheel (any page) or the slider (on this page, with the cursor
// on the Pedal).
void infx_wah_pedal(struct os *s, int value) {
    for (int i = 0; i < FX_SLOTS; i++)
        if (atomic_load(&s->fx.type[i]) == FX_WAH) atomic_store(&s->fx.p[i][0], clamp(value, 0, 127));
    if (s->print_type == FX_WAH) s->print_p[0] = clamp(value, 0, 127);
}

// A pad pressed on this page in PAD: the chain moves to it.
void infx_insert_pad(struct os *s, int slot);
void infx_pad_pressed(struct os *s, int slot) {
    infx_insert_pad(s, slot);
    if (s->screen == OS_INFX && s->infx_mode == FXM_PAD) s->infx_pad = slot % OS_PADS;
}

static const char *const INPUTS[FXIN_COUNT] = {"MONO L", "MONO R", "STEREO", "MIC", "USB", "INST L"};
// The order the Input field steps through them in (INST was added after the others were saved).
static const int INPUT_ORDER[FXIN_COUNT] = {FXIN_MONO_L, FXIN_MONO_R, FXIN_STEREO, FXIN_INST, FXIN_MIC, FXIN_USB};
static const char *const MODES[FXM_COUNT] = {"INPUT", "TRACK/MIXER", "PAD"};
static const char *const TITLES[FXM_COUNT] = {"Input Effects", "Track Effects", "Pad Effects"};

// The input chosen with the wheel (Input field): the hardware's input too, shared with the record pages.
static void input_step(struct os *s, int d) {
    struct fx_chain *c = &s->fx;
    int now = infx_input_of(s), at = 0;
    while (at < FXIN_COUNT - 1 && INPUT_ORDER[at] != now) at++;
    int next = INPUT_ORDER[clamp(at + d, 0, FXIN_COUNT - 1)];
    if (next == now) return;
    if (next < FXIN_MIC) s->infx_line = next;
    int src = next == FXIN_MIC ? INPUT_MIC : next == FXIN_USB ? INPUT_USB : next == FXIN_INST ? INPUT_INST : INPUT_LINE;
    if (src != s->input_src) {
        s->input_src = src;
        if (s->set_input && s->set_input(src) != 0 && src == INPUT_USB) s->usb_missing = 1;
    }
    atomic_store(&c->input, next);
    atomic_store(&c->inst, s->input_src == INPUT_INST); // the instrument stage now, not a frame later
}

static void effects_frame(struct os *s, struct ui *u, const struct input *in);
static void param_set(struct os *s, struct ui *u, int view, int r, int type, int k, int v);

void infx_frame(struct os *s, struct ui *u, const struct input *in) {
    if (s->fx_routing == ROUTE_RACK) { // SIMPLE: the Effects page
        effects_frame(s, u, in);
        return;
    }
    struct fx_chain *c = &s->fx;
    int sl = s->infx_slot = clamp(s->infx_slot, 0, FX_SLOTS - 1), edit = 0;
    if (input_down(in, IN_B1)) { // <Select>: the next effect (Shift: the one before)
        sl = s->infx_slot = (sl + (in->shift ? FX_SLOTS - 1 : 1)) % FX_SLOTS;
        if (s->cursor_infx < I_FX) s->cursor_infx = I_FX;
        s->infx_ppage = 0;
        knobs_free(s);
    }
    int type = atomic_load(&c->type[sl]), p[3];
    // An effect with more than 3 controls (the ASR-10's) shows them 3 at a time: SHIFT + B2/B3 turn the page.
    int np = type > FX_OFF ? fx_param_count(type) : 0, pages = np > 3 ? (np + 2) / 3 : 1;
    s->infx_ppage = clamp(s->infx_ppage, 0, pages - 1);
    if (in->shift && pages > 1 && (input_down(in, IN_B2) || input_down(in, IN_B3))) {
        s->infx_ppage = clamp(s->infx_ppage + (input_down(in, IN_B3) ? 1 : -1), 0, pages - 1);
        knobs_free(s);
    } else {
        if (input_down(in, IN_B2)) { // <Clear>: this one
            slot_set(s, sl, FX_OFF, 0);
            edit = 1;
        }
        if (input_down(in, IN_B3)) { // <Bypass>: the whole chain
            atomic_store(&c->on, !atomic_load(&c->on));
            changed(s, u);
        }
    }
    type = atomic_load(&c->type[sl]);
    int base = s->infx_ppage * 3, shown = np - base < 3 ? np - base : 3; // the controls on this page
    int moves = os_wheel_moves(s, in);
    if (moves && type > FX_OFF && s->cursor_infx == I_1 + shown - 1 && moves > 0 && s->infx_ppage < pages - 1) {
        s->infx_ppage++, s->cursor_infx = I_1, moves = 0, knobs_free(s); // on through the controls
    } else if (moves < 0 && type > FX_OFF && s->cursor_infx == I_1 && s->infx_ppage > 0) {
        s->infx_ppage--, s->cursor_infx = I_3, moves = 0, knobs_free(s);
    }
    base = s->infx_ppage * 3, shown = np - base < 3 ? np - base : 3;
    if (moves) {
        for (int guard = 0; guard < I_FIELDS; guard++) {
            s->cursor_infx = (s->cursor_infx + (moves < 0 ? I_FIELDS - 1 : 1)) % I_FIELDS;
            if (s->cursor_infx == I_INPUT && s->infx_mode == FXM_TRACK) continue; // no input in Track/Mixer
            if ((s->cursor_infx == I_GAIN || s->cursor_infx == I_BRIGHT) && (s->infx_mode != FXM_INPUT || s->input_src != INPUT_INST))
                continue; // Gain and Bright: only for INST
            if (type == FX_OFF && s->cursor_infx > I_FX) continue; // no controls shown
            if (s->cursor_infx >= I_1 + shown) continue; // the last page's fewer
            break;
        }
    }
    for (int k = 0; k < 3; k++) p[k] = k < shown ? atomic_load(&c->p[sl][base + k]) : 0;
    int d = os_wheel_value(s, in) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
    if (d) switch (s->cursor_infx) {
        case I_TYPE:
            set_mode(s, clamp(s->infx_mode + d, 0, FXM_COUNT - 1));
            changed(s, u);
            break;
        case I_ON: atomic_store(&c->on, d > 0); changed(s, u); break;
        case I_GAIN: s->inst_gain = clamp(s->inst_gain + d, 0, 30), s->fx_save_at = (s->frame_ms ? s->frame_ms : 1) + 1500; break;
        case I_BRIGHT:
            s->inst_bright = clamp(s->inst_bright + d * 5, 0, 100), s->fx_save_at = (s->frame_ms ? s->frame_ms : 1) + 1500;
            break;
        case I_INPUT:
            if (s->infx_mode == FXM_PAD) { // which pad
                s->infx_pad = clamp(s->infx_pad + d, 0, OS_PADS - 1);
            } else {
                input_step(s, d);
            }
            changed(s, u);
            break;
        case I_CAT: {
            int k = clamp(s->infx_kind + d, 0, T_COUNT - 1);
            if (k != s->infx_kind) infx_load_preset(s, first_of_kind(k)); // its EMPTY
            changed(s, u);
            break;
        }
        case I_PRESET: { // within the Category
            int i = s->infx_preset, step = d > 0 ? 1 : -1;
            for (int n = d > 0 ? d : -d; n > 0; n--) { // the next of the Category, wherever it is in the list
                int j = i + step;
                while (j >= 0 && j < NPRESETS && PRESETS[j].kind != s->infx_kind) j += step;
                if (j >= 0 && j < NPRESETS) i = j;
            }
            if (i != s->infx_preset || s->infx_edited) infx_load_preset(s, i);
            changed(s, u);
            break;
        }
        case I_FX: {
            // Steps over the reverbs while another slot has one, and the same for delays.
            int t = type, skipped = 0;
            for (int n = d > 0 ? d : -d; n > 0; n--) {
                int next = fx_step_classic(t, d > 0 ? 1 : -1, -1); // ours, then the ASR-10's
                while (next != t && blocked(s, sl, next)) {
                    int after = fx_step_classic(next, d > 0 ? 1 : -1, -1);
                    skipped = 1;
                    if (after == next) {
                        next = t;
                        break;
                    }
                    next = after;
                }
                t = next;
            }
            if (skipped) os_toast(s, u, "1 reverb, 1 delay max");
            if (t != type) {
                slot_set(s, sl, t, 0), knobs_free(s), edit = 1, s->infx_ppage = 0;
                if (t != FX_OFF) atomic_store(&c->on, 1);
            }
            break;
        }
        default: { // in the control's own range (an ASR-10 VAR loads its variation)
            int k = base + s->cursor_infx - I_1;
            if (k < np) param_set(s, u, EV_INPUT, sl, type, k, atomic_load(&c->p[sl][k]) + d), edit = 1;
        }
        }
    if (type != FX_OFF) { // K1-K3: this page's controls, through 0..127
        int q[3], was[3];
        for (int j = 0; j < 3; j++) was[j] = q[j] = j < shown ? fx_param_to127(type, base + j, atomic_load(&c->p[sl][base + j])) : 0;
        int k = knob_params(s, in, q);
        if (k >= 0) {
            for (int j = 0; j < shown; j++)
                if (q[j] != was[j]) param_set(s, u, EV_INPUT, sl, type, base + j, fx_param_from127(type, base + j, q[j]));
            if (k < shown) s->cursor_infx = I_1 + k;
            edit = 1;
        }
    }
    // The slider is the wah's pedal while the cursor is on it.
    if (in->fader_moved && type == FX_WAH && s->cursor_infx == I_1) infx_wah_pedal(s, in->fader);
    if (edit) {
        s->infx_edited = 1;
        changed(s, u);
    }

    type = atomic_load(&c->type[sl]);
    np = type > FX_OFF ? fx_param_count(type) : 0, pages = np > 3 ? (np + 2) / 3 : 1;
    s->infx_ppage = clamp(s->infx_ppage, 0, pages - 1);
    base = s->infx_ppage * 3, shown = np - base < 3 ? np - base : 3;
    if (s->cursor_infx >= I_1 + shown && s->cursor_infx > I_FX) s->cursor_infx = shown > 0 ? I_1 + shown - 1 : I_FX;
    for (int k = 0; k < 3; k++) p[k] = k < shown ? atomic_load(&c->p[sl][base + k]) : 0;
    char v[40];
    lcd_text(u, 0, KEY_ROW, "<Select>");
    lcd_text(u, 9, KEY_ROW, in->shift && pages > 1 ? "<Page" : "<Clear>");
    lcd_text(u, 18, KEY_ROW, in->shift && pages > 1 ? "Page>" : "<Bypass>");
    lcd_rule(u, TITLE_ROW, TITLES[s->infx_mode]);
    lcd_text(u, 0, 3, "Type:");
    draw_field(u, 5, 3, MODES[s->infx_mode], s->cursor_infx == I_TYPE);
    lcd_text(u, 18, 3, "FX:");
    draw_field(u, 21, 3, atomic_load(&c->on) ? "ON" : "OFF", s->cursor_infx == I_ON);
    if (s->infx_mode == FXM_PAD) {
        const struct os_pad *pad = &s->pads[s->infx_pad];
        lcd_text(u, 0, 4, "Pad:");
        snprintf(v, sizeof v, "%c%02d %.6s", 'A' + s->infx_pad / 16, s->infx_pad % 16 + 1, pad->s ? pad->name : "--");
        draw_field(u, 4, 4, v, s->cursor_infx == I_INPUT);
    } else if (s->infx_mode == FXM_TRACK) {
        // nothing: the send levels are on the FX Sends page (the mixer's Shift+B3), as help says
    } else {
        lcd_text(u, 0, 4, "Input:");
        draw_field(u, 6, 4, INPUTS[infx_input_of(s)], s->cursor_infx == I_INPUT);
    }
    float load = atomic_load_explicit(&c->load, memory_order_relaxed);
    snprintf(v, sizeof v, "CPU%3d%%", atomic_load(&c->on) ? (int)(load * 100 + 0.5f) : 0);
    if (s->infx_mode == FXM_INPUT && s->input_src == INPUT_INST) { // INST: its gain and Bright in place of the CPU
        snprintf(v, sizeof v, "+%ddB", s->inst_gain);
        draw_field(u, 13, 4, v, s->cursor_infx == I_GAIN);
        snprintf(v, sizeof v, "Brt%d", s->inst_bright);
        draw_field(u, 20, 4, v, s->cursor_infx == I_BRIGHT);
    } else if (s->infx_mode != FXM_TRACK) {
        lcd_text(u, 19, 4, v);
    }
    lcd_text(u, 0, 5, "Category:");
    draw_field(u, 9, 5, TYPE_NAMES[s->infx_kind], s->cursor_infx == I_CAT);
    lcd_text(u, 0, 6, "Preset:");
    snprintf(v, sizeof v, "%s%s", PRESETS[s->infx_preset].name, s->infx_edited ? "*" : "");
    draw_field(u, 7, 6, v, s->cursor_infx == I_PRESET);
    for (int i = 0; i < FX_SLOTS; i++) { // three columns of three; an empty place is just its number
        int t = atomic_load(&c->type[i]), col = i / 3 * 9, row = 7 + i % 3;
        if (t) snprintf(v, sizeof v, "%d %s", i + 1, fx_short(t));
        else snprintf(v, sizeof v, "%d", i + 1);
        if (i == sl) lcd_inverse(u, col, row, v);
        else lcd_text(u, col, row, v);
    }
    snprintf(v, sizeof v, "Effect %d:", sl + 1);
    lcd_text(u, 0, 10, v);
    draw_field(u, 9, 10, fx_name(type), s->cursor_infx == I_FX);
    for (int i = 0; i < shown; i++) {
        if (type == FX_WAH && i == 0) snprintf(v, sizeof v, "K1/Slider Pedal:");
        else snprintf(v, sizeof v, "K%d %.11s:", i + 1, fx_param_name(type, base + i));
        lcd_text(u, 0, 11 + i, v);
        fx_param_text(type, base + i, p[i], tempo(s), v, sizeof v);
        if (strlen(v) > 9) v[9] = 0;
        draw_field(u, type == FX_WAH && i == 0 ? 16 : 15, 11 + i, v, s->cursor_infx == I_1 + i);
    }
    if (type == FX_OFF && s->cursor_infx > I_FX) s->cursor_infx = I_FX;
    if (!s->input_thru && s->infx_mode == FXM_INPUT) lcd_text(u, 0, BOTTOM_ROW, "Input Thru OFF: not heard");
    else if (pages > 1) {
        snprintf(v, sizeof v, "Page %d/%d SHIFT+B2/B3", s->infx_ppage + 1, pages);
        lcd_rule(u, BOTTOM_ROW, v);
    } else lcd_rule(u, BOTTOM_ROW, 0);
    ui_wake(u, 250); // the CPU readout
}

// ---- The mixer's FX Sends page ----

void os_sends_push(struct os *s) {
    pthread_mutex_lock(&s->seq.lock);
    const struct seq_sequence *q = &s->seq.sequence[s->seq.current];
    for (int t = 0; t < SEQ_TRACKS; t++) rack_track_sends(s, t + 1, q->track[t].send);
    pthread_mutex_unlock(&s->seq.lock);
}

void sends_open(struct os *s) {
    s->screen = OS_SENDS;
    s->fader_caught = 0;
}

void sends_frame(struct os *s, struct ui *u, const struct input *in) {
    if (s->fx_routing == ROUTE_RACK) {
        rack_sends_frame(s, u, in);
        return;
    }
    struct seq *sq = &s->seq;
    if (input_down(in, IN_B3) && in->shift) { // SHIFT + B3 <Inserts>: the channel's insert effects
        inserts_open(s);
        ui_wake(u, 1);
        return;
    }
    if (input_down(in, IN_B3)) { // <Back>: the mixer
        s->screen = OS_MIXER;
        ui_wake(u, 1);
        return;
    }
    if (input_down(in, IN_B1)) s->sends_fx = (s->sends_fx + FX_SLOTS - 1) % FX_SLOTS, s->fader_caught = 0;
    if (input_down(in, IN_B2)) s->sends_fx = (s->sends_fx + 1) % FX_SLOTS, s->fader_caught = 0;
    pthread_mutex_lock(&sq->lock);
    if (s->mixer_track / 16 != s->bank) { // PAD BANK: the same place in the next sixteen
        s->mixer_track = s->bank * 16 + s->mixer_track % 16;
        if (s->mixer_track >= SEQ_TRACKS) s->mixer_track = SEQ_TRACKS - 1;
        s->fader_caught = 0;
    }
    int t = s->mixer_track, fx = s->sends_fx, changed_send = 0;
    struct seq_sequence *q = &sq->sequence[sq->current];
    unsigned char *send = q->track[t].send;
    if (in->fader_moved) { // the slider is the send, once it reaches it
        int last = s->fader_last, now = in->fader, at = send[fx] * 127 / 100;
        s->fader_last = now;
        int pos = os_knob_take(s, &s->fader_caught, last, now, at);
        if (pos >= 0) send[fx] = (unsigned char)(pos * 100 / 127), changed_send = 1;
    }
    int d = (os_ctl_busy(s) ? 0 : in->encoder) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS); // not the knobs' shaking
    if (d) send[fx] = (unsigned char)clamp(send[fx] + d, 0, 100), changed_send = 1;
    unsigned char mine[FX_SLOTS];
    memcpy(mine, send, sizeof mine);
    char line[LCD_COLS + 8], name[24];
    int type = atomic_load(&s->fx.type[fx]);
    lcd_text(u, 0, KEY_ROW, "<FX->");
    lcd_text(u, 9, KEY_ROW, "<FX+>");
    lcd_text(u, in->shift ? 17 : 20, KEY_ROW, in->shift ? "<Inserts>" : "<Back>");
    // On the 2000XL layout the lines under the tabs sit XL_DROP lower and the bars are that much
    // shorter; DEFAULT as it was.
    int dy = XL_DROP, top = 48 + dy, span = 120 - dy;
    snprintf(line, sizeof line, "Trk:%c%02d %-.14s", 'A' + t / 16, t + 1, q->track[t].name);
    lcd_text_y(u, 0, CELL_H + dy, line);
    snprintf(name, sizeof name, "Send %d: %s", fx + 1, type ? fx_name(type) : "(empty)");
    lcd_rule_y(u, TITLE_ROW * CELL_H + dy, name);
    for (int i = 0; i < 16; i++) { // the bank's sixteen sends to this effect, as bars
        int tr = s->bank * 16 + i;
        if (tr >= SEQ_TRACKS) break;
        int lvl = q->track[tr].send[fx], h = lvl * span / 100, x = i * 20 + 3;
        if (tr == t) {
            lcd_fill(u, x - 2, top, 18, 1, LCD_FG), lcd_fill(u, x - 2, 172, 18, 1, LCD_FG);
            lcd_fill(u, x - 2, top, 1, 173 - top, LCD_FG), lcd_fill(u, x + 15, top, 1, 173 - top, LCD_FG);
        }
        if (h > 0) lcd_fill(u, x + 2, 170 - h, 10, h, LCD_FG);
        else lcd_fill(u, x + 2, 169, 10, 1, LCD_FG);
        char n[4];
        snprintf(n, sizeof n, "%02d", tr + 1);
        lcd_small_text(u, x + 1, 176, n, LCD_FG);
    }
    pthread_mutex_unlock(&sq->lock);
    if (changed_send) rack_track_sends(s, t + 1, mine);
    snprintf(line, sizeof line, "Send:%3d (Slider, Wheel)", mine[fx]);
    lcd_text(u, 0, 12, line);
    char all[80];
    int pos = 0; // this track's nine sends, small
    for (int i = 0; i < FX_SLOTS && pos < (int)sizeof all - 8; i++) pos += snprintf(all + pos, sizeof all - pos, "%d:%d ", i + 1, mine[i]);
    lcd_small_text(u, 2, 13 * CELL_H + 4, all, LCD_FG);
    if (s->infx_mode != FXM_TRACK || !atomic_load(&s->fx.on))
        lcd_inverse(u, 0, BOTTOM_ROW, " Off: KNOB FX Type TRACK  ");
    else
        lcd_rule(u, BOTTOM_ROW, 0);
}

// ---- Chains on the card (Save/Load, FX CHAIN) ----

// The chain a file goes to or from: the Track/Mixer one, or the input one (PAD's while in use).
static int chain_mode(const struct os *s, int track) {
    if (track) return FXM_TRACK;
    return s->infx_mode == FXM_PAD ? FXM_PAD : FXM_INPUT;
}

int infx_chain_save(struct os *s, const char *path, int track) {
    keep_config(s);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    const struct fx_config *c = &s->fx_cfg[chain_mode(s, track)];
    fprintf(f, "mpc600s fx chain 1\n%d\n", c->kind);
    for (int i = 0; i < FX_SLOTS; i++) fprintf(f, "%d %d %d %d\n", c->type[i], c->p[i][0], c->p[i][1], c->p[i][2]);
    return fclose(f) == 0 ? 0 : -1;
}

// Into its chain, marked edited (it is no preset any more): the one in use straight away, or the
// other kept for when its mode is chosen.
int infx_chain_load(struct os *s, const char *path, int track) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char head[64];
    int kind, ok = fgets(head, sizeof head, f) && strncmp(head, "mpc600s fx chain", 16) == 0 && fscanf(f, "%d", &kind) == 1;
    int type[FX_SLOTS], p[FX_SLOTS][3];
    for (int i = 0; ok && i < FX_SLOTS; i++) ok = fscanf(f, "%d %d %d %d", &type[i], &p[i][0], &p[i][1], &p[i][2]) == 4;
    fclose(f);
    if (!ok) return -1;
    int mode = chain_mode(s, track);
    if (mode != s->infx_mode) { // not the one in use: into its keeping
        struct fx_config *c = &s->fx_cfg[mode];
        int reverb = 0, delay = 0;
        for (int i = 0; i < FX_SLOTS; i++) {
            int ty = fx_known(type[i]) ? type[i] : FX_OFF, cat = ty ? fx_cat_of(ty) : -1;
            if (mode != FXM_TRACK && ((cat == FXC_REVERB && reverb++) || (cat == FXC_DELAY && delay++))) ty = FX_OFF;
            c->type[i] = ty;
            for (int k = 0; k < 3; k++) c->p[i][k] = clamp(p[i][k], 0, 127);
        }
        c->kind = clamp(kind, 0, T_COUNT - 1), c->preset = first_of_kind(c->kind), c->edited = 1;
        return 0;
    }
    for (int i = 0; i < FX_SLOTS; i++) {
        int pp[3] = {clamp(p[i][0], 0, 127), clamp(p[i][1], 0, 127), clamp(p[i][2], 0, 127)};
        slot_set(s, i, fx_known(type[i]) ? type[i] : FX_OFF, pp);
    }
    for (int i = 0; i < FX_SLOTS; i++) // the rule where it holds
        if (blocked(s, i, atomic_load(&s->fx.type[i]))) slot_set(s, i, FX_OFF, 0);
    s->infx_kind = clamp(kind, 0, T_COUNT - 1);
    s->infx_preset = first_of_kind(s->infx_kind);
    s->infx_edited = 1;
    atomic_store(&s->fx.on, 1);
    keep_config(s);
    return 0;
}

// ---- Insert effects ----
//
// The selected channel's inserts (SHIFT + B3 on FX Sends): its sound through them in series,
// before its fader, pan and sends. Eight insert slots shared by every track: each effect uses as
// many as it costs (1 light, 2 medium, 4 a reverb), and one that will not fit is not taken.

enum { INS_SEL, INS_CAT, INS_FX, INS_P1, INS_P2, INS_P3, INS_FIELDS };

static int clampi_ins(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

int inserts_used(const struct os *s) {
    int n = 0;
    for (int i = 0; i < FX_INSERTS; i++)
        if (atomic_load(&((struct os *)s)->ins.track[i])) n += fx_insert_weight(atomic_load(&((struct os *)s)->ins.type[i]));
    return n;
}

// The track's inserts in chain order: their slots in the pool, how many.
static int chain_of(const struct os *s, int track, int *out) {
    int n = 0;
    struct fx_inserts *ins = (struct fx_inserts *)&s->ins;
    for (int pos = 0; pos < FX_INSERTS; pos++)
        for (int i = 0; i < FX_INSERTS; i++)
            if (atomic_load(&ins->track[i]) == track + 1 && atomic_load(&ins->pos[i]) == pos) out[n++] = i;
    return n;
}

void inserts_push(struct os *s) {
    int tracks[ENGINE_INSERTS] = {0}, n = 0;
    for (int i = 0; i < FX_INSERTS; i++) {
        int t = atomic_load(&s->ins.track[i]), seen = 0;
        for (int k = 0; k < n; k++) seen |= tracks[k] == t;
        if (t && !seen && n < ENGINE_INSERTS) tracks[n++] = t;
    }
    engine_set_inserts(s->engine, tracks);
}

void inserts_open(struct os *s) {
    s->screen = OS_INSERT;
    s->ins_cursor = INS_FX, s->ins_sel = 0;
}

static void set_type(struct os *s, int slot, int type) {
    atomic_store(&s->ins.type[slot], type);
    for (int k = 0; k < FX_PARAMS; k++) atomic_store(&s->ins.p[slot][k], fx_param_default(type, k));
}

// An effect for this insert, from `from` on in direction d (within cat, or all): the first that
// fits in the slots left. Its message if none does.
static int fitting(struct os *s, int slot, int from, int d, int cat, struct ui *u) {
    int free_slots = FX_INSERT_SLOTS - inserts_used(s) + fx_insert_weight(atomic_load(&s->ins.type[slot]));
    int t = from, tried = 0;
    while (tried++ < FX_COUNT) {
        if (t > FX_OFF && fx_insert_weight(t) <= free_slots) return t;
        int next = fx_step_classic(t, d, cat);
        if (next == t) break;
        t = next;
    }
    char msg[48];
    snprintf(msg, sizeof msg, "%s needs %d slots: %d left", fx_name(from), fx_insert_weight(from), free_slots);
    os_toast(s, u, msg);
    return -1;
}

static void ins_add(struct os *s, struct ui *u, int track) {
    int chain[FX_INSERTS], n = chain_of(s, track, chain), slot = -1;
    for (int i = 0; i < FX_INSERTS && slot < 0; i++)
        if (!atomic_load(&s->ins.track[i])) slot = i;
    if (slot < 0 || inserts_used(s) >= FX_INSERT_SLOTS) {
        os_toast(s, u, "All 8 insert slots in use");
        return;
    }
    if (s->fx_routing == ROUTE_RACK && rack_units(s, 0) >= RACK_MAX_UNITS) { // the Rack's one budget
        os_toast(s, u, "All 16 effect units in use");
        return;
    }
    // A light one to start (an EQ): one slot, changed with the wheel.
    atomic_store(&s->ins.type[slot], FX_OFF);
    int t = fitting(s, slot, fx_cat_first(FXC_EQ), 1, -1, u);
    if (t < 0) return;
    set_type(s, slot, t);
    atomic_store(&s->ins.pos[slot], n);
    atomic_store(&s->ins.track[slot], track + 1);
    s->ins_sel = n, s->ins_cursor = INS_FX;
    inserts_push(s);
}

static void ins_remove(struct os *s, int track) {
    int chain[FX_INSERTS], n = chain_of(s, track, chain);
    if (!n) return;
    int at = clampi_ins(s->ins_sel, 0, n - 1);
    atomic_store(&s->ins.track[chain[at]], 0);
    atomic_store(&s->ins.type[chain[at]], FX_OFF);
    for (int k = at + 1; k < n; k++) atomic_store(&s->ins.pos[chain[k]], k - 1); // the rest close up
    if (s->ins_sel >= n - 1) s->ins_sel = n - 2 < 0 ? 0 : n - 2;
    inserts_push(s);
}

void inserts_frame(struct os *s, struct ui *u, const struct input *in) {
    if (input_down(in, IN_B1)) { // <Back>: FX Sends
        s->screen = OS_SENDS;
        ui_wake(u, 1);
        return;
    }
    int t = s->mixer_track;
    if (t / 16 != s->bank) t = s->mixer_track = s->bank * 16 + t % 16 < SEQ_TRACKS ? s->bank * 16 + t % 16 : SEQ_TRACKS - 1;
    int chain[FX_INSERTS], n = chain_of(s, t, chain);
    if (input_down(in, IN_B3) && !in->shift) ins_add(s, u, t); // <Add>: at the end of this channel's chain
    if (input_down(in, IN_B2) && !in->shift && n) ins_remove(s, t); // <Remove> the one shown
    n = chain_of(s, t, chain);
    if (s->ins_sel >= n) s->ins_sel = n ? n - 1 : 0;
    int slot = n ? chain[s->ins_sel] : -1, type = slot >= 0 ? atomic_load(&s->ins.type[slot]) : FX_OFF;
    // More than 3 controls (an ASR-10 effect): SHIFT + B2/B3 turn their page; the wheel walks on into the next.
    int np = type > FX_OFF ? fx_param_count(type) : 0, pages = np > 3 ? (np + 2) / 3 : 1;
    if (s->ins_ppage >= pages) s->ins_ppage = pages - 1;
    if (s->ins_ppage < 0) s->ins_ppage = 0;
    int base = s->ins_ppage * 3, shown = np - base < 3 ? np - base : 3;
    int mv = os_wheel_moves(s, in);
    if (mv > 0 && s->ins_cursor == INS_P1 + shown - 1 && s->ins_ppage < pages - 1) {
        s->ins_ppage++, s->ins_cursor = INS_P1;
    } else if (mv < 0 && s->ins_cursor == INS_P1 && s->ins_ppage > 0) {
        s->ins_ppage--, s->ins_cursor = INS_P3;
    } else {
        s->ins_cursor = os_cursor_step(s, in, s->ins_cursor, INS_FIELDS);
        if (s->ins_cursor >= INS_P1 + shown) s->ins_cursor = mv > 0 ? INS_SEL : shown > 0 ? INS_P1 + shown - 1 : INS_FX;
    }
    base = s->ins_ppage * 3, shown = np - base < 3 ? np - base : 3;
    int d = (os_ctl_busy(s) ? 0 : os_wheel_value(s, in)) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS); // not the knobs' shaking
    if (d && slot >= 0) {
        switch (s->ins_cursor) {
        case INS_SEL: s->ins_sel = clampi_ins(s->ins_sel + d, 0, n - 1), s->ins_ppage = 0; break;
        case INS_CAT: { // ours' categories, then ASR-10
            int cat = clampi_ins(fx_cat_classic(type) + d, 0, FX_CATS - !fx_has_asr());
            if (cat != fx_cat_classic(type)) {
                int to = fitting(s, slot, cat == FX_CATS ? FX_OURS : fx_cat_first(cat), 1, cat, u);
                if (to > 0) set_type(s, slot, to), s->ins_ppage = 0;
            }
            break;
        }
        case INS_FX: {
            int next = fx_step_classic(type, d, -1);
            if (next > FX_OFF && next != type) {
                int to = fitting(s, slot, next, d > 0 ? 1 : -1, -1, u);
                if (to > 0) set_type(s, slot, to), s->ins_ppage = 0;
            }
            break;
        }
        default: {
            int k = base + s->ins_cursor - INS_P1;
            if (k < np) param_set(s, u, EV_INSERT, slot, type, k, atomic_load(&s->ins.p[slot][k]) + d);
            break;
        }
        }
    }
    if (in->shift && pages > 1 && (input_down(in, IN_B2) || input_down(in, IN_B3)))
        s->ins_ppage = clampi_ins(s->ins_ppage + (input_down(in, IN_B3) ? 1 : -1), 0, pages - 1);
    base = s->ins_ppage * 3, shown = np - base < 3 ? np - base : 3;
    for (int k = 0; k < shown && slot >= 0; k++) // K1-K3: this page's three controls
        if (in->knob_moved[k])
            param_set(s, u, EV_INSERT, slot, type, base + k, fx_param_from127(type, base + k, in->knob[k])), s->ins_cursor = INS_P1 + k;
    type = slot >= 0 ? atomic_load(&s->ins.type[slot]) : FX_OFF;
    np = type > FX_OFF ? fx_param_count(type) : 0, pages = np > 3 ? (np + 2) / 3 : 1;
    if (s->ins_ppage >= pages) s->ins_ppage = pages - 1;
    base = s->ins_ppage * 3, shown = np - base < 3 ? np - base : 3;

    char line[LCD_COLS + 16], v[32];
    lcd_text(u, 0, KEY_ROW, "<Back>");
    if (in->shift && pages > 1) lcd_text(u, 8, KEY_ROW, "<Page"), lcd_text(u, 21, KEY_ROW, "Page>");
    else {
        if (n) lcd_text(u, 8, KEY_ROW, "<Remove>");
        lcd_text(u, 21, KEY_ROW, "<Add>");
    }
    snprintf(line, sizeof line, "Trk:%c%02d %-.14s", 'A' + t / 16, t + 1, s->seq.sequence[s->seq.current].track[t].name);
    lcd_text(u, 0, 1, line);
    lcd_rule(u, TITLE_ROW, "Insert Effects");
    int used = inserts_used(s), cpu = (int)(atomic_load(&s->engine->load) * 100.0f + 0.5f);
    snprintf(line, sizeof line, "Slots: %d/%d used  CPU %d%%", used, FX_INSERT_SLOTS, cpu);
    lcd_text(u, 0, 3, line);
    int pos = 0; // the chain: 1 PLATE > 2 EQ3
    line[0] = 0;
    for (int i = 0; i < n && pos < LCD_COLS; i++)
        pos += snprintf(line + pos, sizeof line - (size_t)pos, "%s%d %s", i ? ">" : "", i + 1, fx_short(atomic_load(&s->ins.type[chain[i]])));
    lcd_text(u, 0, 4, n ? line : "No inserts: B3 <Add>");
    lcd_rule(u, 5, 0);
    if (slot >= 0) {
        const char *labels[INS_FIELDS] = {"Insert:", "Category:", "Effect:", "", "", ""};
        for (int f = 0; f < INS_FIELDS; f++) {
            int row = 6 + f + (f >= INS_P1);
            char lab[24];
            if (f >= INS_P1 + shown) break;
            if (f >= INS_P1) snprintf(lab, sizeof lab, "K%d %.10s:", f - INS_P1 + 1, fx_param_name(type, base + f - INS_P1));
            else snprintf(lab, sizeof lab, "%s", labels[f]);
            if (f == INS_SEL) snprintf(v, sizeof v, " %d of %d ", s->ins_sel + 1, n);
            else if (f == INS_CAT) snprintf(v, sizeof v, " %s ", fx_is_asr(type) ? "ASR-10" : fx_cat_name(fx_cat_of(type)));
            else if (f == INS_FX) snprintf(v, sizeof v, " %s (%d) ", fx_name(type), fx_insert_weight(type));
            else {
                char pv[16];
                fx_param_text(type, base + f - INS_P1, atomic_load(&s->ins.p[slot][base + f - INS_P1]), atomic_load(&s->ins.bpm10) / 10.0, pv, sizeof pv);
                snprintf(v, sizeof v, " %s ", pv);
            }
            int col = f >= INS_P1 ? 14 : (int)strlen(lab);
            if (col < (int)strlen(lab)) col = (int)strlen(lab);
            lcd_text(u, 0, row, lab);
            if (col + (int)strlen(v) > LCD_COLS) v[LCD_COLS - col] = 0;
            if (f == s->ins_cursor) lcd_inverse(u, col, row, v);
            else lcd_text(u, col, row, v);
        }
        lcd_rule(u, 9, 0);
        int w = fx_insert_weight(type); // what this one costs, and what is left
        snprintf(line, sizeof line, "Uses %d slot%s: %d left", w, w == 1 ? "" : "s", FX_INSERT_SLOTS - used);
        lcd_text(u, 0, 13, line);
        if (pages > 1) { // SHIFT + B2/B3 turn it
            snprintf(line, sizeof line, "P%d/%d", s->ins_ppage + 1, pages);
            lcd_text(u, LCD_COLS - (int)strlen(line), 13, line);
        }
    } else {
        lcd_text(u, 0, 7, "8 insert slots, shared by");
        lcd_text(u, 0, 8, "every track. Each effect");
        lcd_text(u, 0, 9, "uses 1 (light), 2 (medium)");
        lcd_text(u, 0, 10, "or 4 (reverb) of them.");
        lcd_text(u, 0, 12, "Tip: use reverb as a send");
    }
    lcd_rule(u, BOTTOM_ROW, 0);
    ui_wake(u, 250); // the CPU figure moves
}

// Saved with the project: track,pos,type,p1,p2,p3 for each insert (an ASR-10 effect's other
// controls after), ';' between.
void inserts_save_line(const struct os *s, char *b, size_t n) {
    size_t pos = 0;
    b[0] = 0;
    struct fx_inserts *ins = (struct fx_inserts *)&s->ins;
    for (int i = 0; i < FX_INSERTS && pos < n; i++) {
        int t = atomic_load(&ins->track[i]);
        if (!t) continue;
        pos += (size_t)snprintf(b + pos, n - pos, "%d,%d,%d,%d,%d,%d;", t, atomic_load(&ins->pos[i]), atomic_load(&ins->type[i]),
                                atomic_load(&ins->p[i][0]), atomic_load(&ins->p[i][1]), atomic_load(&ins->p[i][2]));
        if (pos > 0 && pos < n && b[pos - 1] == ';') {
            pos--;
            for (int k = 3, ty = atomic_load(&ins->type[i]); k < fx_param_count(ty) && pos < n; k++)
                pos += (size_t)snprintf(b + pos, n - pos, ",%d", atomic_load(&ins->p[i][k]));
            if (pos < n) pos += (size_t)snprintf(b + pos, n - pos, ";");
        }
    }
}

void inserts_load_line(struct os *s, const char *line) {
    for (int i = 0; i < FX_INSERTS; i++) atomic_store(&s->ins.track[i], 0), atomic_store(&s->ins.type[i], FX_OFF);
    int i = 0, used = 0;
    const char *p = line;
    while (p && *p && i < FX_INSERTS) {
        int t, pos, type, a, b2, c;
        if (sscanf(p, "%d,%d,%d,%d,%d,%d", &t, &pos, &type, &a, &b2, &c) == 6 && ((t > 0 && t <= SEQ_TRACKS) || (t >= ENGINE_INS_PAD && t < ENGINE_INS_PAD + ENGINE_PADS)) && fx_known(type) &&
            used + fx_insert_weight(type) <= FX_INSERT_SLOTS) {
            atomic_store(&s->ins.track[i], t), atomic_store(&s->ins.pos[i], clampi_ins(pos, 0, FX_INSERTS - 1));
            s->ins_by_pad = t >= ENGINE_INS_PAD; // the rows say which
            atomic_store(&s->ins.type[i], type);
            int q[FX_PARAMS] = {a, b2, c}, nq = 3;
            const char *e = p;
            for (int skip = 0; skip < 6 && e; skip++) e = strchr(e, ','), e = e ? e + 1 : 0; // past the six
            while (e && nq < FX_PARAMS && (!strchr(p, ';') || e < strchr(p, ';'))) {
                char *end;
                long x = strtol(e, &end, 10);
                if (end == e) break;
                q[nq++] = (int)x, e = *end == ',' ? end + 1 : 0;
            }
            for (int k = 0; k < FX_PARAMS; k++)
                atomic_store(&s->ins.p[i][k], k < nq && k < fx_param_count(type) ? fx_param_clamp(type, k, q[k]) : fx_param_default(type, k));
            used += fx_insert_weight(type), i++;
        }
        p = strchr(p, ';');
        if (p) p++;
    }
    inserts_push(s);
}

// ---- The Effects page (FX Routing SIMPLE) ----
//
// KNOB FX, in the ASR-10's look, three views. INPUT: three effects on the input. BUS: the effect
// on each of the three send buses the mixer's K1-K3 send to. INSERT: eight rows, each a track and
// its one insert. Each row's effect is picked the same way: CAT (ASR first), then the effect.

static const int VIEW_ROWS[EV_COUNT] = {RACK_BUSES, FX_INSERTS, FXE_INPUTS};

static int ecat_of(int type) {
    return type <= FX_OFF ? -1 : fx_is_asr(type) ? 0 : 1 + fx_cat_of(type);
}

static const char *ecat_name(int c) {
    return c == 0 ? "ASR-10" : c > 0 ? fx_cat_name(c - 1) : "---";
}

static int ecat_first(int c) {
    if (c > 0) return fx_cat_first(c - 1);
    for (int t = FX_OFF + 1; t < FX_COUNT; t++)
        if (fx_is_asr(t)) return t;
    return FX_OFF; // no ASR-10 effect ported yet
}

// d steps on from type within category c; turning back past its first: OFF.
static int ecat_step(int type, int d, int c) {
    if (type <= FX_OFF) return d > 0 ? ecat_first(c) : FX_OFF;
    int t = type;
    if (c == 0) { // ASR: in number order
        for (int n = d > 0 ? d : -d; n > 0; n--) {
            int k = t + (d > 0 ? 1 : -1);
            while (k > FX_OFF && k < FX_COUNT && !fx_is_asr(k)) k += d > 0 ? 1 : -1;
            if (k <= FX_OFF) return FX_OFF;
            if (k < FX_COUNT) t = k;
        }
        return t;
    }
    t = fx_step(type, d, c - 1);
    return t == type && d < 0 ? FX_OFF : t;
}

static atomic_int *row_type(struct os *s, int view, int r) {
    return view == EV_INPUT ? &s->fx.type[r] : view == EV_TRACK ? &s->rack.type[r][0] : &s->ins.type[r];
}

static atomic_int *row_p(struct os *s, int view, int r, int k) {
    return view == EV_INPUT ? &s->fx.p[r][k] : view == EV_TRACK ? &s->rack.p[r][0][k] : &s->ins.p[r][k];
}

static int row_set(struct os *s, struct ui *u, int view, int r, int type) {
    if (view == EV_INPUT) { // SIMPLE: no reverb or delay limit
        slot_set(s, r, type, 0);
        if (type != FX_OFF) atomic_store(&s->fx.on, 1);
        changed(s, u);
    } else if (view == EV_TRACK) {
        if (!rack_put(s, u, r, 0, type)) return 0;
    } else {
        set_type(s, r, type);
    }
    knobs_free(s);
    s->fxe_page = 0;
    return 1;
}

// Control k of row r's effect set to v (in its range). An ASR-10 effect's VAR sets them all.
static void param_set(struct os *s, struct ui *u, int view, int r, int type, int k, int v) {
    v = fx_param_clamp(type, k, v);
    if (fx_is_asr(type) && k == 0) {
        int p[FX_PARAMS] = {0};
        fx_asr_variation(type, v, p);
        for (int j = 1; j < fx_param_count(type); j++) atomic_store(row_p(s, view, r, j), p[j]);
    }
    atomic_store(row_p(s, view, r, k), v);
    if (view == EV_INPUT) changed(s, u);
}

// The insert rows' places in their tracks' chains: in row order, so a track on two rows runs
// the upper one first.
static void ins_simple_pos(struct os *s) {
    for (int i = 0; i < FX_INSERTS; i++) {
        int t = atomic_load(&s->ins.track[i]), pos = 0;
        for (int j = 0; j < i; j++) pos += t && atomic_load(&s->ins.track[j]) == t;
        atomic_store(&s->ins.pos[i], pos);
    }
    inserts_push(s);
}

// An insert row's track: any track (one track may have several rows), or 0: none. Per pad, a
// pad of the program (ENGINE_INS_PAD + its slot), one pad on up to all eight rows.
static void ins_track_step(struct os *s, int r, int d) {
    int t = atomic_load(&s->ins.track[r]);
    if (s->ins_by_pad) {
        int base = ENGINE_INS_PAD + os_pad_slot(s, 0), p = t >= base && t < base + OS_PADS ? t - base + 1 : 0;
        p = clamp(p + d, 0, OS_PADS);
        t = p ? base + p - 1 : 0;
    } else {
        t = t >= ENGINE_INS_PAD ? 0 : clamp(t + d, 0, SEQ_TRACKS);
    }
    atomic_store(&s->ins.track[r], t);
    ins_simple_pos(s);
}

// Per track or per pad: the rows keep their effects and lose their tracks or pads.
static void ins_mode_set(struct os *s, struct ui *u, int by_pad) {
    if (by_pad == s->ins_by_pad) return;
    s->ins_by_pad = by_pad;
    for (int i = 0; i < FX_INSERTS; i++) atomic_store(&s->ins.track[i], 0);
    ins_simple_pos(s);
    os_toast(s, u, by_pad ? "INSERTS PER PAD: PICK EACH ROW'S PAD" : "INSERTS PER TRACK: PICK EACH ROW'S TRACK");
}

// A pad hit with the cursor on an insert row's pad: that pad.
void infx_insert_pad(struct os *s, int slot) {
    if (s->screen != OS_INFX || s->fx_routing != ROUTE_RACK || s->fxe_view != EV_INSERT || !s->ins_by_pad) return;
    int f = s->fxe_field;
    if (f < EF_TRK || f >= EF_TRK + FX_INSERTS) return;
    atomic_store(&s->ins.track[f - EF_TRK], ENGINE_INS_PAD + os_pad_slot(s, slot % OS_PADS));
    ins_simple_pos(s);
}

void infx_routing_changed(struct os *s) {
    if (s->fx_routing != ROUTE_RACK) { // back to CLASSIC: its Type as it was
        if (s->fxe_simple) s->fxe_simple = 0, set_mode(s, s->fxe_classic_mode);
        if (s->ins_by_pad) { // CLASSIC's inserts are per track: the pads' rows go
            s->ins_by_pad = 0;
            for (int i = 0; i < FX_INSERTS; i++)
                if (atomic_load(&s->ins.track[i]) >= ENGINE_INS_PAD) atomic_store(&s->ins.track[i], 0), atomic_store(&s->ins.type[i], FX_OFF);
            inserts_push(s);
        }
        return;
    }
    if (!s->fxe_simple) s->fxe_simple = 1, s->fxe_classic_mode = s->infx_mode;
    if (s->infx_mode != FXM_INPUT) set_mode(s, FXM_INPUT); // the chain stays on the input
    for (int i = FXE_INPUTS; i < FX_SLOTS; i++)
        if (atomic_load(&s->fx.type[i]) != FX_OFF) slot_set(s, i, FX_OFF, 0);
    // CAT starts on ASR (0), the first category
}

// KNOB FX pressed on the Effects page: TRACK, INPUT, INSERT, round again.
void infx_next_view(struct os *s) {
    s->fxe_view = (s->fxe_view + 1) % EV_COUNT;
    s->fxe_page = 0, s->fxe_ask = 0;
    s->fxe_field = EF_ROW + s->fxe_row[s->fxe_view];
    knobs_free(s);
}

// A row's effect changed by the wheel or CATEGORY: a second insert reverb asks first.
static void row_pick(struct os *s, struct ui *u, int view, int r, int type) {
    row_set(s, u, view, r, type); // a second insert reverb: no question, a note on the page
}

// ---- Drawing: two letters, as the ASR-10 emulator does. The ASR-10's own (ASR font, 12 x 16) for
// what is set: effect names, their controls and values, the fields. The small MPC letters (6 x 8)
// for the page's own words: view tabs, column heads, labels, key names, CPU, page.

static int col_x(int col) { return LCD_X + col * CELL_W; }

static void small(struct ui *u, int x, int y, const char *t) { lcd_small_text(u, x, y, t, LCD_FG); }

static void small_right(struct ui *u, int y, const char *t) { // flush with the right edge
    small(u, LCD_X + LCD_COLS * CELL_W - (int)strlen(t) * SMALL_W, y, t);
}

// A field in the ASR-10's letters at pixel row y: " TEXT ", a light bar under the cursor.
static void field_y(struct ui *u, int col, int y, const char *t, int on) {
    char b[40];
    snprintf(b, sizeof b, " %s ", t);
    int n = (int)strlen(b);
    if (col + n > LCD_COLS) n = LCD_COLS - col;
    if (on) lcd_fill(u, col_x(col) - 1, y - 1, n * CELL_W, CELL_H - 1, LCD_FG); // the letters' 14 rows and one over
    for (int i = 0; i < n; i++) lcd_glyph(u, col_x(col) + i * CELL_W, y, b[i], on ? LCD_BG : LCD_FG);
}

static void text_y(struct ui *u, int col, int y, const char *t) { // ASR letters, not a field
    for (int i = 0; t[i] && col + i < LCD_COLS; i++) lcd_glyph(u, col_x(col + i), y, t[i], LCD_FG);
}

// A key's name under B1 (col 0), B2 (col 9) or B3 (col 19): small letters in a frame.
static void key_cap(struct ui *u, int col, const char *t) {
    int w = 7 * CELL_W, x = col_x(col) - 2;
    lcd_box(u, x, 0, w, 12);
    small(u, x + (w - (int)strlen(t) * SMALL_W) / 2 + 1, 3, t);
}

static void hline(struct ui *u, int x, int y, int w) { lcd_fill(u, x, y, w, 1, LCD_FG); }

#define CPU_WARN 0.75f // the engine's share of an audio block over which the CPU meter warns

// The CPU meter, flush right; too high, "HIGH" in a light bar before it.
static void cpu_meter(struct ui *u, int y, const char *t, int high) {
    small_right(u, y, t);
    if (!high) return;
    int x = LCD_X + LCD_COLS * CELL_W - (int)strlen(t) * SMALL_W - 6 - 4 * SMALL_W - 4;
    lcd_fill(u, x - 2, y - 2, 4 * SMALL_W + 4, 11, LCD_FG);
    lcd_small_text(u, x, y, "HIGH", LCD_BG);
}

// The three views as tabs, the one shown framed; with the cursor on it, filled (turn: the next).
static const char *const VIEW_TAB[EV_COUNT] = {"TRACK/SEND", "INSERT", "INPUT"};

static void view_tabs(struct ui *u, int view, int on) {
    int y = 17, w = LCD_COLS * CELL_W / EV_COUNT;
    hline(u, LCD_X, y + 11, LCD_COLS * CELL_W);
    for (int i = 0; i < EV_COUNT; i++) {
        int x = LCD_X + i * w, tw = (int)strlen(VIEW_TAB[i]) * SMALL_W, tx = x + (w - tw) / 2;
        if (i == view && on) {
            lcd_fill(u, x + 2, y - 2, w - 4, 14, LCD_FG);
            lcd_small_text(u, tx, y + 1, VIEW_TAB[i], LCD_BG);
        } else {
            if (i == view) lcd_box(u, x + 2, y - 2, w - 4, 14);
            small(u, tx, y + 1, VIEW_TAB[i]);
        }
    }
}

static const char *row_name(int view, int i, char *b, size_t n) {
    if (view == EV_TRACK) snprintf(b, n, "SEND %c", 'A' + i);
    else if (view == EV_INPUT) snprintf(b, n, "FX %d", i + 1);
    else snprintf(b, n, "ROW %d", i + 1);
    return b;
}

// The question, on its own page: B1 <NO>, B3 <YES>.
static void draw_ask(struct os *s, struct ui *u, int view, int r) {
    char what[24], v[48];
    key_cap(u, 0, "NO");
    key_cap(u, 19, "YES");
    view_tabs(u, view, 0);
    const char *L[4] = {0, 0, 0, 0};
    char q[32];
    int type = atomic_load(row_type(s, view, r));
    if (s->fxe_ask == FXE_ASK_CLEAR) {
        snprintf(q, sizeof q, "CLEAR %s?", row_name(view, r, what, sizeof what));
        L[0] = q;
    } else {
        L[0] = "A REVERB IS ALREADY ON", L[1] = "AN INSERT. MORE THAN ONE", L[2] = "INSERT REVERB IS NOT", L[3] = "ADVISED (CPU). USE IT?";
    }
    for (int i = 0; i < 4 && L[i]; i++) {
        snprintf(v, sizeof v, " %-24.24s ", L[i]);
        lcd_inverse(u, 0, 4 + i, v);
    }
    if (s->fxe_ask == FXE_ASK_CLEAR) {
        snprintf(v, sizeof v, "%s WILL BE TURNED OFF.", type > FX_OFF ? fx_name(type) : "THE EFFECT");
        small(u, col_x(1), 6 * CELL_H, v);
        if (view == EV_INSERT) small(u, col_x(1), 6 * CELL_H + 12, "THE ROW'S TRACK OR PAD IS CLEARED TOO.");
    }
    small(u, col_x(1), 11 * CELL_H, "B1 = NO, KEEP IT        B3 = YES");
    ui_wake(u, 250);
}

static void effects_frame(struct os *s, struct ui *u, const struct input *in) {
    if (s->infx_mode != FXM_INPUT) infx_routing_changed(s);
    int view = s->fxe_view = clamp(s->fxe_view, 0, EV_COUNT - 1), rows = VIEW_ROWS[view];
    int r = s->fxe_row[view] = clamp(s->fxe_row[view], 0, rows - 1);
    char v[48];
    int answered = 0;
    if (s->fxe_ask) { // a question: B1 <NO>, B3 <YES>
        answered = input_down(in, IN_B1) || input_down(in, IN_B3);
        if (input_down(in, IN_B3)) {
            if (s->fxe_ask == FXE_ASK_CLEAR) {
                row_set(s, u, view, r, FX_OFF);
                if (view == EV_INSERT) atomic_store(&s->ins.track[r], 0), ins_simple_pos(s);
            } else {
                row_set(s, u, view, r, s->fxe_ask_type);
            }
            s->fxe_ask = 0;
        } else if (input_down(in, IN_B1)) {
            s->fxe_ask = 0;
        }
        if (s->fxe_ask) {
            draw_ask(s, u, view, r);
            return;
        }
    }
    struct input keys = *in;
    if (answered) keys.down &= ~((1u << IN_B1) | (1u << IN_B3)); // the answer's key does nothing more
    in = &keys;
    int shift_page = in->shift && (input_down(in, IN_B2) || input_down(in, IN_B3));
    if (!in->shift && input_down(in, IN_B1) && atomic_load(row_type(s, view, r)) > FX_OFF) s->fxe_ask = FXE_ASK_CLEAR; // <CLEAR>, once asked
    else if (!in->shift && input_down(in, IN_B1) && view == EV_INSERT && atomic_load(&s->ins.track[r])) s->fxe_ask = FXE_ASK_CLEAR;
    if (!in->shift && input_down(in, IN_B3) && view == EV_TRACK) { // <MIXER>: K1-K3 on the buses
        seq_mixer_open(s);
        s->mixer_eq = 0;
        ui_wake(u, 1);
        return;
    }
    // A row's own field set from outside (or left from before): that row is the one picked.
    if (s->fxe_field >= EF_ROW && s->fxe_field < EF_ROW + rows) r = s->fxe_field - EF_ROW;
    else if (view == EV_INSERT && s->fxe_field >= EF_TRK && s->fxe_field < EF_TRK + rows) r = s->fxe_field - EF_TRK;
    if (r != s->fxe_row[view]) s->fxe_row[view] = r, s->fxe_page = 0, knobs_free(s);

    int type = atomic_load(row_type(s, view, r)), np = type > FX_OFF ? fx_param_count(type) : 0;
    int pages = np ? (np + 2) / 3 : 1;
    s->fxe_page = clamp(s->fxe_page, 0, pages - 1);
    if (pages > 1 && shift_page) { // SHIFT + B2 / B3: the controls' page back or on
        s->fxe_page = (s->fxe_page + (input_down(in, IN_B2) ? pages - 1 : 1)) % pages;
        knobs_free(s);
    }
    // The page is in two halves: the top (the view, its rows' categories and effects) and the
    // controls of the row with the '>'. The wheel stays in its half; B2 goes to the other (and a
    // K knob moved, to the controls).
    int lower = s->fxe_field >= EF_K1 && s->fxe_field < EF_K1 + 3;
    if (!in->shift && input_down(in, IN_B2)) {
        if (lower) s->fxe_field = EF_ROW + r, lower = 0;
        else if (np) s->fxe_field = EF_K1, s->fxe_page = 0, lower = 1, knobs_free(s);
        else os_toast(s, u, "NO EFFECT: NOTHING TO SET");
    }
    if (lower && !np) s->fxe_field = EF_ROW + r, lower = 0; // its effect gone: nothing below
    int base = s->fxe_page * 3, nk = np - base < 3 ? np - base : 3; // K1-K3: controls base..base + nk - 1

    // The fields, in the wheel's order: the view, the view's own settings, then each row in turn:
    // its track (INSERT), CATEGORY, its effect, then every one of its controls, the page turning
    // with them. A field is kept with its row (lr: -1 for the page's own) and page (lp), so the
    // wheel walks all of them, either way.
    int lf[8 * (3 + FX_PARAMS) + 8], lr[8 * (3 + FX_PARAMS) + 8], lp[8 * (3 + FX_PARAMS) + 8], n = 0, at = 0;
#define ADD(fld, row) (lf[n] = (fld), lp[n] = 0, lr[n++] = (row))
    ADD(EF_TYPE, -1);
    if (view == EV_INPUT) {
        ADD(EF_ON, -1), ADD(EF_IN, -1);
        if (s->input_src == INPUT_INST) ADD(EF_GAIN, -1), ADD(EF_BRT, -1);
    }
    if (view == EV_INSERT) ADD(EF_MODE, -1);
    if (lower) { // the controls: all of the picked row's, the page turning with them
        n = 0;
        for (int k = 0; k < np; k++) ADD(EF_K1 + k % 3, r), lp[n - 1] = k / 3;
    } else {
        for (int i = 0; i < rows; i++) {
            if (view == EV_INSERT) ADD(EF_TRK + i, i);
            ADD(EF_CAT, i), ADD(EF_ROW + i, i);
        }
    }
#undef ADD
    while (at < n && !(lf[at] == s->fxe_field && (lr[at] < 0 || (lr[at] == r && (!lower || lp[at] == s->fxe_page))))) at++;
    if (at == n) { // not on this view (or page): the row's effect, or the page's first control
        s->fxe_field = lower ? EF_K1 : EF_ROW + r;
        for (at = 0; at < n - 1 && !(lf[at] == s->fxe_field && (!lower || lp[at] == s->fxe_page)); at++) {}
    }
    int moves = os_wheel_moves(s, in);
    if (moves) {
        at = ((at + moves) % n + n) % n;
        s->fxe_field = lf[at];
        if (lr[at] >= 0 && lr[at] != r) { // on to another row
            s->fxe_row[view] = r = lr[at], knobs_free(s);
            type = atomic_load(row_type(s, view, r));
            if (type > FX_OFF) s->fxe_cat = ecat_of(type);
        }
        if (lr[at] >= 0 && lp[at] != s->fxe_page) s->fxe_page = lp[at], knobs_free(s); // the control's page
        np = type > FX_OFF ? fx_param_count(type) : 0, pages = np ? (np + 2) / 3 : 1;
        base = s->fxe_page * 3, nk = np - base < 3 ? np - base : 3;
    }
    int f = s->fxe_field;
    // CATEGORY only picks where the EFFECT field looks: it never changes an effect. Away from the
    // two, it shows the row's effect's own category.
    if (type > FX_OFF && f != EF_CAT && f != EF_ROW + r) s->fxe_cat = ecat_of(type);
    int cat = s->fxe_cat = clamp(s->fxe_cat, ECAT_LO, ECATS - 1);

    int d = os_wheel_value(s, in) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
    if (d) {
        if (f == EF_TYPE) {
            s->fxe_view = clamp(view + d, 0, EV_COUNT - 1);
            s->fxe_page = 0;
            knobs_free(s);
            ui_wake(u, 1);
            return;
        } else if (f == EF_ON) {
            atomic_store(&s->fx.on, d > 0), changed(s, u);
        } else if (f == EF_IN) {
            input_step(s, d), changed(s, u);
        } else if (f == EF_GAIN) {
            s->inst_gain = clamp(s->inst_gain + d, 0, 30), s->fx_save_at = (s->frame_ms ? s->frame_ms : 1) + 1500;
        } else if (f == EF_BRT) {
            s->inst_bright = clamp(s->inst_bright + d * 5, 0, 100), s->fx_save_at = (s->frame_ms ? s->frame_ms : 1) + 1500;
        } else if (f == EF_MODE) {
            ins_mode_set(s, u, d > 0);
        } else if (f >= EF_TRK && f < EF_TRK + FX_INSERTS) {
            ins_track_step(s, r, d);
        } else if (f >= EF_ROW && f < EF_ROW + FX_INSERTS) {
            // In the category shown: from the row's effect if it is one of them, else its first.
            int next = type > FX_OFF && ecat_of(type) != cat ? ecat_first(cat) : ecat_step(type, d, cat); // either way: into it
            if (next == FX_OFF && type == FX_OFF && d > 0) os_toast(s, u, "NO EFFECTS IN THIS CATEGORY");
            else if (next != type) row_pick(s, u, view, r, next);
        } else if (f == EF_CAT) {
            s->fxe_cat = cat = clamp(cat + d, ECAT_LO, ECATS - 1); // the effect stays until EFFECT is turned
        } else if (f >= EF_K1 && f - EF_K1 < nk) {
            int k = base + f - EF_K1;
            param_set(s, u, view, r, type, k, atomic_load(row_p(s, view, r, k)) + d);
        }
    }
    type = atomic_load(row_type(s, view, r));
    np = type > FX_OFF ? fx_param_count(type) : 0, pages = np ? (np + 2) / 3 : 1;
    s->fxe_page = clamp(s->fxe_page, 0, pages - 1), base = s->fxe_page * 3, nk = np - base < 3 ? np - base : 3;
    if (nk > 0) { // K1-K3: this page's controls, each taken over once it reaches the value
        int p[3] = {0, 0, 0}, was[3];
        for (int k = 0; k < nk; k++) was[k] = p[k] = fx_param_to127(type, base + k, atomic_load(row_p(s, view, r, base + k)));
        int k = knob_params(s, in, p);
        if (k >= 0 && k < nk) {
            for (int j = 0; j < nk; j++)
                if (p[j] != was[j]) param_set(s, u, view, r, type, base + j, fx_param_from127(type, base + j, p[j]));
            s->fxe_field = EF_K1 + k;
        }
    }
    if (in->fader_moved && s->fxe_field >= EF_K1 && s->fxe_field - EF_K1 < nk) { // the slider: the control under the cursor
        int k = base + s->fxe_field - EF_K1;
        param_set(s, u, view, r, type, k, fx_param_from127(type, k, in->fader));
    }
    if (in->fader_moved && type == FX_WAH && view == EV_INPUT && s->fxe_field == EF_K1 && base == 0) infx_wah_pedal(s, in->fader);
    if (s->fxe_field >= EF_K1 && s->fxe_field - EF_K1 >= nk) s->fxe_field = EF_ROW + r; // the page has fewer
    f = s->fxe_field;

    if (s->fxe_ask) { // asked just now
        draw_ask(s, u, view, s->fxe_row[view]);
        return;
    }
    // Keys.
    if (in->shift) {
        if (pages > 1) key_cap(u, 9, "PAGE <"), key_cap(u, 19, "PAGE >");
    } else {
        key_cap(u, 0, "CLEAR");
        key_cap(u, 9, f >= EF_K1 && f < EF_K1 + 3 ? "EFFECT SELECT" : "PARAMETERS");
        if (view == EV_TRACK) key_cap(u, 19, "MIXER");
    }
    view_tabs(u, view, f == EF_TYPE);
    float load = 0;
    if (view == EV_INPUT) load = atomic_load(&s->fx.on) ? atomic_load_explicit(&s->fx.load, memory_order_relaxed) : 0;
    else if (view == EV_TRACK)
        for (int b = 0; b < RACK_BUSES; b++) load += atomic_load(&s->rack.type[b][0]) > FX_OFF ? atomic_load(&s->rack.load[b][0]) : 0;
    else
        for (int i = 0; i < FX_INSERTS; i++)
            load += atomic_load(&s->ins.track[i]) && atomic_load(&s->ins.type[i]) > FX_OFF ? atomic_load(&s->ins.load[i]) : 0;
    char cpu[16];
    snprintf(cpu, sizeof cpu, "CPU %d%%", (int)(load * 100 + 0.5f));
    // No limit on the effects: a warning by the meter once the whole engine takes too much of
    // each audio block (it may start to click).
    int cpu_high = atomic_load_explicit(&s->engine->load, memory_order_relaxed) > CPU_WARN;

    // Where things sit, in pixels. INSERT packs its eight rows tighter.
    int y = 32, pitch = view == EV_INSERT ? 14 : 17;
    if (view == EV_INPUT) {
        small(u, col_x(0), y + 4, "FX");
        field_y(u, 1, y, atomic_load(&s->fx.on) ? "ON" : "OFF", f == EF_ON);
        small(u, col_x(7), y + 4, "INPUT");
        field_y(u, 10, y, INPUTS[infx_input_of(s)], f == EF_IN);
        cpu_meter(u, y + 4, cpu, cpu_high);
        y += 17;
        if (s->input_src == INPUT_INST) {
            small(u, col_x(0), y + 4, "GAIN");
            snprintf(v, sizeof v, "+%dDB", s->inst_gain);
            field_y(u, 2, y, v, f == EF_GAIN);
            small(u, col_x(11), y + 4, "BRIGHT");
            snprintf(v, sizeof v, "%d", s->inst_bright);
            field_y(u, 15, y, v, f == EF_BRT);
            y += 17;
        }
        y += 2;
    } else if (view == EV_INSERT) {
        small(u, col_x(0), y + 4, "MODE");
        field_y(u, 2, y, s->ins_by_pad ? "TO PAD" : "TO TRACK", f == EF_MODE);
        cpu_meter(u, y + 4, cpu, cpu_high);
        y += 17;
    }
    // CATEGORY on top: where the EFFECT field looks, for the row with the '>'.
    small(u, col_x(0), y + 4, "CATEGORY");
    field_y(u, 4, y, ecat_name(cat), f == EF_CAT);
    if (view == EV_TRACK) cpu_meter(u, y + 4, cpu, cpu_high);
    y += view == EV_INSERT ? 17 : 21;
    // The list: column heads (small), then a row each. The picked row has the '>' and its number
    // or letter is the SEL field; INSERT's TRACK/PAD column and EFFECT column are kept apart.
    int c_trk = 3, c_fx = view == EV_INSERT ? 11 : 4;
    small(u, col_x(0), y, view == EV_TRACK ? "SEND" : view == EV_INPUT ? "FX" : "ROW");
    if (view == EV_INSERT) small(u, col_x(c_trk) + 6, y, s->ins_by_pad ? "PAD" : "TRACK");
    small(u, col_x(c_fx) + 6, y, "EFFECT");
    if (view == EV_INSERT && pages > 1) snprintf(v, sizeof v, "PAGE %d/%d", s->fxe_page + 1, pages), small_right(u, y, v);
    y += 9;
    hline(u, LCD_X, y, LCD_COLS * CELL_W);
    int list_top = y;
    y += view == EV_INSERT ? 2 : 3;
    for (int i = 0; i < rows; i++, y += pitch) {
        int t = atomic_load(row_type(s, view, i));
        if (i == r) lcd_glyph(u, col_x(0), y, '>', LCD_FG);
        char id[4];
        snprintf(id, sizeof id, view == EV_TRACK ? "%c" : "%d", view == EV_TRACK ? 'A' + i : i + 1);
        text_y(u, 2, y, id);
        if (view == EV_INSERT) {
            int tr = atomic_load(&s->ins.track[i]);
            if (tr >= ENGINE_INS_PAD) snprintf(v, sizeof v, "%c%02d", 'A' + (tr - ENGINE_INS_PAD) % OS_PADS / 16, (tr - ENGINE_INS_PAD) % 16 + 1);
            else if (tr) snprintf(v, sizeof v, "TRK %d", tr);
            else snprintf(v, sizeof v, "---");
            field_y(u, c_trk, y, v, i == r && f == EF_TRK + i);
        }
        snprintf(v, sizeof v, "%.*s", LCD_COLS - c_fx - 2, t > FX_OFF ? fx_name(t) : "OFF");
        field_y(u, c_fx, y, v, i == r && f == EF_ROW + i);
    }
    if (view == EV_INSERT) { // the columns' rules
        lcd_fill(u, col_x(c_trk) - 2, list_top - 9, 1, y - list_top + 9, LCD_FG);
        lcd_fill(u, col_x(c_fx) - 2, list_top - 9, 1, y - list_top + 9, LCD_FG);
    }
    hline(u, LCD_X, y, LCD_COLS * CELL_W);
    y += view == EV_INSERT ? 3 : 4;
    if (view != EV_INSERT) {
        y += 6;
        snprintf(v, sizeof v, "%s CONTROLS", row_name(view, r, (char[24]){0}, 24));
        small(u, col_x(0), y, type > FX_OFF ? v : "NO EFFECT: NOTHING TO SET");
        if (pages > 1) snprintf(v, sizeof v, "PAGE %d/%d", s->fxe_page + 1, pages), small_right(u, y, v);
        y += 11;
    }
    // K1-K3: this page's controls, NAME=VALUE in the ASR-10's way.
    for (int k = 0; k < nk; k++, y += 16) {
        int i = base + k, var = fx_is_asr(type) && i == 0;
        snprintf(v, sizeof v, "K%d", k + 1);
        small(u, col_x(0), y + 4, v);
        snprintf(v, sizeof v, "%s=", fx_param_name(type, i));
        text_y(u, 1, y, v);
        char pv[32];
        fx_param_text(type, i, atomic_load(row_p(s, view, r, i)), tempo(s), pv, sizeof pv);
        int col = 1 + (int)strlen(v); // long ASR-10 names (and a VAR): the value right after the '='
        if (!var && col < 12) col = 12;
        pv[LCD_COLS - col - 2 > 0 ? LCD_COLS - col - 2 : 0] = 0;
        field_y(u, col, y, pv, f == EF_K1 + k);
    }
    if (view == EV_INPUT && !s->input_thru) small(u, col_x(0), UI_H - 10, "INPUT THRU IS OFF: THE INPUT IS NOT HEARD");
    ui_wake(u, 250); // the CPU readout
}
