// The FX Rack (FX Routing: RACK, Additional Settings 6): three send buses A, B and C, one for
// each K knob, every track sending to each; each bus a chain of up to four effects, with its
// Return. The FX Sends page (mixer, B3) shows a track's three sends; <Rack> there opens the
// buses. CLASSIC keeps the nine Track FX sends of KNOB FX as they were.
#include "lcd.h"
#include "os.h"

#include <stdio.h>
#include <string.h>

static int clampr(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

enum { R_BUS, R_RET, R_SLOT, R_CAT, R_FX, R_P1, R_P2, R_P3, R_FIELDS };

void rack_init(struct os *s) {
    fx_rack_init(&s->rack);
    s->fx.rack = &s->rack;
    s->rack_bus = 0, s->rack_cursor = R_FX;
    s->fx_routing = ROUTE_RACK; // SIMPLE, unless the settings say CLASSIC
}

int rack_units(const struct os *s, int *asr) {
    struct os *m = (struct os *)s;
    int n = 0, a = 0;
    for (int b = 0; b < RACK_BUSES; b++)
        for (int i = 0; i < RACK_BUS_SLOTS; i++) {
            int t = atomic_load(&m->rack.type[b][i]);
            if (t > FX_OFF) n++, a += fx_is_asr(t);
        }
    for (int i = 0; i < FX_INSERTS; i++) {
        int t = atomic_load(&m->ins.type[i]);
        if (atomic_load(&m->ins.track[i]) && t > FX_OFF) n++, a += fx_is_asr(t);
    }
    if (asr) *asr = a;
    return n;
}

void rack_track_sends(struct os *s, int track, const unsigned char *levels) {
    unsigned char l[ENGINE_SENDS];
    memcpy(l, levels, sizeof l);
    if (s->fx_routing == ROUTE_RACK) // A-C only: the other six are not buses here
        for (int i = RACK_BUSES; i < ENGINE_SENDS; i++) l[i] = 0;
    engine_track_sends(s->engine, track, l);
}

void rack_routing(struct os *s, int routing) {
    s->fx_routing = routing == ROUTE_RACK ? ROUTE_RACK : ROUTE_CLASSIC;
    atomic_store(&s->rack.on, s->fx_routing == ROUTE_RACK);
    if (s->fx_routing == ROUTE_RACK && s->sends_fx >= RACK_BUSES) s->sends_fx = 0;
    infx_routing_changed(s);
    if (s->engine) os_sends_push(s);
}

void rack_open(struct os *s, int bus) {
    s->screen = OS_RACK;
    s->rack_bus = clampr(bus, 0, RACK_BUSES - 1);
}

static void rack_set(struct os *s, int b, int i, int type) {
    for (int k = 0; k < fx_param_count(type) && k < RACK_PARAMS; k++) atomic_store(&s->rack.p[b][i][k], fx_param_default(type, k));
    s->rack_page = 0;
    atomic_store(&s->rack.type[b][i], type);
}

// Whether `type` may go in this slot: the units left (ASR-10 effects not limited: the CPU meter warns). Its message if not.
static int fits(struct os *s, struct ui *u, int b, int i, int type) {
    int asr, n = rack_units(s, &asr), was = atomic_load(&s->rack.type[b][i]);
    if (was > FX_OFF) n--, asr -= fx_is_asr(was);
    char msg[48];
    if (type > FX_OFF && n + 1 > RACK_MAX_UNITS) {
        snprintf(msg, sizeof msg, "All %d effect units in use", RACK_MAX_UNITS);
        os_toast(s, u, msg);
        return 0;
    }
    return 1;
}

// Control k of a slot's effect to v, in its range; an ASR-10 effect's VAR sets them all.
static void rack_param(struct os *s, int b, int i, int type, int k, int v) {
    v = fx_param_clamp(type, k, v);
    if (fx_is_asr(type) && k == 0) {
        int p[FX_PARAMS] = {0};
        fx_asr_variation(type, v, p);
        for (int j = 1; j < fx_param_count(type) && j < RACK_PARAMS; j++) atomic_store(&s->rack.p[b][i][j], p[j]);
    }
    atomic_store(&s->rack.p[b][i][k], v);
}

int rack_put(struct os *s, struct ui *u, int bus, int slot, int type) {
    if (type > FX_OFF && !fits(s, u, bus, slot, type)) return 0;
    rack_set(s, bus, slot, type);
    return 1;
}

void rack_frame(struct os *s, struct ui *u, const struct input *in) {
    struct fx_rack *r = &s->rack;
    if (input_down(in, IN_B1)) { // <Back>: FX Sends
        s->screen = OS_SENDS;
        ui_wake(u, 1);
        return;
    }
    int b = s->rack_bus, i = clampr(s->cursor_sends, 0, RACK_BUS_SLOTS - 1);
    s->cursor_sends = i;
    if (input_down(in, IN_B3)) s->rack_bus = b = (b + 1) % RACK_BUSES, s->rack_page = 0; // <Bus>: the next
    int type = atomic_load(&r->type[b][i]), np = fx_param_count(type), pages = (np + 2) / 3;
    if (s->rack_page >= pages) s->rack_page = 0;
    if (input_down(in, IN_B2) && pages > 1) s->rack_page = (s->rack_page + 1) % pages; // <Next>: the next three controls
    int base = s->rack_page * 3; // K1-K3 are controls base..base+2
    s->rack_cursor = os_cursor_step(s, in, s->rack_cursor, R_FIELDS);
    int d = (os_ctl_busy(s) ? 0 : os_wheel_value(s, in)) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
    if (d) {
        switch (s->rack_cursor) {
        case R_BUS: s->rack_bus = b = clampr(b + d, 0, RACK_BUSES - 1); break;
        case R_RET: atomic_store(&r->ret[b], clampr(atomic_load(&r->ret[b]) + d, 0, 100)); break;
        case R_SLOT: s->cursor_sends = i = clampr(i + d, 0, RACK_BUS_SLOTS - 1); break;
        case R_CAT: {
            int cat = type > FX_OFF ? clampr(fx_cat_of(type) + d, 0, FX_CATS - 1) : (d > 0 ? 0 : -1);
            if (cat >= 0 && (type == FX_OFF || cat != fx_cat_of(type)) && fits(s, u, b, i, fx_cat_first(cat)))
                rack_set(s, b, i, fx_cat_first(cat));
            break;
        }
        case R_FX: {
            int next = fx_step(type, d, -1);
            if (next != type && (next == FX_OFF || fits(s, u, b, i, next))) rack_set(s, b, i, next);
            break;
        }
        default: {
            int k = base + s->rack_cursor - R_P1;
            if (k < np) rack_param(s, b, i, type, k, atomic_load(&r->p[b][i][k]) + d);
            break;
        }
        }
    }
    type = atomic_load(&r->type[b][i]), np = fx_param_count(type);
    for (int k = 0; k < 3; k++) // K1-K3: this page's three controls
        if (in->knob_moved[k] && base + k < np) rack_param(s, b, i, type, base + k, fx_param_from127(type, base + k, in->knob[k])), s->rack_cursor = R_P1 + k;
    if (in->fader_moved) { // the slider: whatever the cursor is on
        int c = s->rack_cursor, v127 = in->fader;
        if (c == R_RET) atomic_store(&r->ret[b], v127 * 100 / 127);
        else if (c >= R_P1 && base + c - R_P1 < np) rack_param(s, b, i, type, base + c - R_P1, fx_param_from127(type, base + c - R_P1, v127));
    }

    char line[LCD_COLS + 16], v[40];
    lcd_text(u, 0, KEY_ROW, "<Back>");
    if (pages > 1) lcd_text(u, 9, KEY_ROW, "<Next>");
    lcd_text(u, 21, KEY_ROW, "<Send>");
    int asr, units = rack_units(s, &asr);
    snprintf(line, sizeof line, "Units %d/%d ASR-10 %d", units, RACK_MAX_UNITS, asr);
    lcd_text(u, 0, 1, line);
    snprintf(line, sizeof line, "FX Rack: Send %c", 'A' + b);
    lcd_rule(u, TITLE_ROW, line);
    float total = 0;
    for (int k = 0; k < RACK_BUS_SLOTS; k++) { // the chain, each unit's measured share of a block
        int t = atomic_load(&r->type[b][k]);
        float ld = t > FX_OFF ? atomic_load(&r->load[b][k]) : 0;
        total += ld;
        if (t > FX_OFF) snprintf(line, sizeof line, "%c%d %-16.16s%3d%%", k == i ? '>' : ' ', k + 1, fx_name(t), (int)(ld * 100 + 0.5f));
        else snprintf(line, sizeof line, "%c%d ----", k == i ? '>' : ' ', k + 1);
        lcd_text(u, 0, 3 + k, line);
    }
    if (pages > 1) snprintf(line, sizeof line, "Controls %d/%d", s->rack_page + 1, pages);
    lcd_rule(u, 7, pages > 1 ? line : 0);
    for (int f = 0; f < R_FIELDS; f++) {
        static const int ROW[R_FIELDS] = {8, 8, 9, 10, 11, 12, 13, 14}, COL[R_FIELDS] = {0, 9, 0, 0, 0, 0, 0, 0};
        char lab[24];
        lab[0] = 0;
        switch (f) {
        case R_BUS: snprintf(lab, sizeof lab, "Send:"), snprintf(v, sizeof v, " %c ", 'A' + b); break;
        case R_RET: snprintf(lab, sizeof lab, "Return:"), snprintf(v, sizeof v, " %d ", atomic_load(&r->ret[b])); break;
        case R_SLOT: snprintf(lab, sizeof lab, "Slot:"), snprintf(v, sizeof v, " %d of %d ", i + 1, RACK_BUS_SLOTS); break;
        case R_CAT: snprintf(lab, sizeof lab, "Category:"), snprintf(v, sizeof v, " %s ", type ? fx_cat_name(fx_cat_of(type)) : "--"); break;
        case R_FX: snprintf(lab, sizeof lab, "Effect:"), snprintf(v, sizeof v, " %s ", type ? fx_name(type) : "OFF"); break;
        default: {
            int k = base + f - R_P1;
            if (k >= np) continue;
            char pv[16];
            fx_param_text(type, k, atomic_load(&r->p[b][i][k]), atomic_load(&r->bpm10) / 10.0, pv, sizeof pv);
            snprintf(lab, sizeof lab, "K%d %s:", f - R_P1 + 1, fx_param_name(type, k));
            snprintf(v, sizeof v, " %s ", pv);
        }
        }
        int col = COL[f] + (int)strlen(lab);
        if (f >= R_P1 && col < 14) col = 14;
        if (col + (int)strlen(v) > LCD_COLS) v[LCD_COLS - col > 0 ? LCD_COLS - col : 0] = 0;
        lcd_text(u, COL[f], ROW[f], lab);
        if (f == s->rack_cursor) lcd_inverse(u, col, ROW[f], v);
        else lcd_text(u, col, ROW[f], v);
    }
    if (!atomic_load(&r->on)) lcd_inverse(u, 0, 1, " Off: FX Routing CLASSIC ");
    (void)total;
    ui_wake(u, 250); // the loads move
}

void rack_sends_frame(struct os *s, struct ui *u, const struct input *in) {
    struct seq *sq = &s->seq;
    if (input_down(in, IN_B3) && in->shift) { // SHIFT + B3 <Inserts>
        inserts_open(s);
        ui_wake(u, 1);
        return;
    }
    if (input_down(in, IN_B3)) { // <Back>: the mixer
        s->screen = OS_MIXER;
        ui_wake(u, 1);
        return;
    }
    if (s->sends_fx >= RACK_BUSES) s->sends_fx = 0;
    if (input_down(in, IN_B1)) s->sends_fx = (s->sends_fx + 1) % RACK_BUSES, s->fader_caught = 0; // <Bus>
    if (input_down(in, IN_B2)) { // <Rack>: the selected bus's chain
        rack_open(s, s->sends_fx);
        ui_wake(u, 1);
        return;
    }
    pthread_mutex_lock(&sq->lock);
    if (s->mixer_track / 16 != s->bank) {
        s->mixer_track = s->bank * 16 + s->mixer_track % 16;
        if (s->mixer_track >= SEQ_TRACKS) s->mixer_track = SEQ_TRACKS - 1;
        s->fader_caught = 0;
    }
    int t = s->mixer_track, bus = s->sends_fx, changed = 0;
    struct seq_sequence *q = &sq->sequence[sq->current];
    unsigned char *send = q->track[t].send;
    for (int k = 0; k < RACK_BUSES; k++) { // K1-K3: sends A-C
        if (!in->knob_moved[k]) continue;
        int last = s->knob_last[k], now = in->knob[k], at = send[k] * 127 / 100;
        s->knob_last[k] = now;
        int pos = os_knob_take(s, &s->knob_caught[k], last, now, at);
        if (pos >= 0) send[k] = (unsigned char)(pos * 100 / 127), changed = 1;
        s->sends_fx = bus = k;
    }
    if (in->fader_moved) { // the slider: the selected bus's send
        int last = s->fader_last, now = in->fader, at = send[bus] * 127 / 100;
        s->fader_last = now;
        int pos = os_knob_take(s, &s->fader_caught, last, now, at);
        if (pos >= 0) send[bus] = (unsigned char)(pos * 100 / 127), changed = 1;
    }
    int d = (os_ctl_busy(s) ? 0 : in->encoder) + input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
    if (d) send[bus] = (unsigned char)clampr(send[bus] + d, 0, 100), changed = 1;
    unsigned char mine[ENGINE_SENDS];
    memcpy(mine, send, sizeof mine);
    char line[LCD_COLS + 16];
    lcd_text(u, 0, KEY_ROW, "<Send>");
    lcd_text(u, 9, KEY_ROW, "<Rack>");
    lcd_text(u, in->shift ? 17 : 20, KEY_ROW, in->shift ? "<Inserts>" : "<Back>");
    int dy = XL_DROP, top = 48 + 4 * CELL_H + dy, span = 120 - 4 * CELL_H - dy;
    snprintf(line, sizeof line, "Trk:%c%02d %-.14s", 'A' + t / 16, t + 1, q->track[t].name);
    lcd_text_y(u, 0, CELL_H + dy, line);
    lcd_rule_y(u, TITLE_ROW * CELL_H + dy, "Sends A B C (K1 K2 K3)");
    for (int k = 0; k < RACK_BUSES; k++) { // each bus: this track's send, and its first effect
        int first = FX_OFF, n = 0;
        for (int i = 0; i < RACK_BUS_SLOTS; i++) {
            int ty = atomic_load(&s->rack.type[k][i]);
            if (ty > FX_OFF) n++, first = first ? first : ty;
        }
        char fx[24];
        if (n > 1) snprintf(fx, sizeof fx, "%.11s +%d", fx_name(first), n - 1);
        else snprintf(fx, sizeof fx, "%.14s", n ? fx_name(first) : "(empty)");
        snprintf(line, sizeof line, "%c%c:%3d %s", k == bus ? '>' : ' ', 'A' + k, mine[k], fx);
        if (k == bus) lcd_inverse(u, 0, 3 + k, line);
        else lcd_text(u, 0, 3 + k, line);
    }
    for (int i = 0; i < 16; i++) { // the bank's sixteen sends to the selected bus, as bars
        int tr = s->bank * 16 + i;
        if (tr >= SEQ_TRACKS) break;
        int lvl = q->track[tr].send[bus], h = lvl * span / 100, x = i * 20 + 3;
        if (tr == t) {
            lcd_fill(u, x - 2, top, 18, 1, LCD_FG), lcd_fill(u, x - 2, 172, 18, 1, LCD_FG);
            lcd_fill(u, x - 2, top, 1, 173 - top, LCD_FG), lcd_fill(u, x + 15, top, 1, 173 - top, LCD_FG);
        }
        if (h > 0) lcd_fill(u, x + 2, 170 - h, 10, h, LCD_FG);
        else lcd_fill(u, x + 2, 169, 10, 1, LCD_FG);
        // its number under it in the page's own letters: two digits, one over the other
        lcd_glyph(u, x + 1, 11 * CELL_H, (char)('0' + (tr + 1) / 10 % 10), LCD_FG);
        lcd_glyph(u, x + 1, 12 * CELL_H, (char)('0' + (tr + 1) % 10), LCD_FG);
    }
    pthread_mutex_unlock(&sq->lock);
    if (changed) rack_track_sends(s, t + 1, mine);
    lcd_rule(u, BOTTOM_ROW, 0);
}

// Saved with the project (FX Routing is a setting, not in it): 1 (the format), then each bus:
// its return, then type and controls for each slot.
void rack_save_line(const struct os *s, char *b, size_t n) {
    struct fx_rack *r = (struct fx_rack *)&s->rack;
    size_t pos = (size_t)snprintf(b, n, "1");
    for (int k = 0; k < RACK_BUSES && pos < n; k++) {
        pos += (size_t)snprintf(b + pos, n - pos, ";%d", atomic_load(&r->ret[k]));
        for (int i = 0; i < RACK_BUS_SLOTS && pos < n; i++) {
            int ty = atomic_load(&r->type[k][i]);
            pos += (size_t)snprintf(b + pos, n - pos, ",%d", ty);
            for (int c = 0; c < fx_param_count(ty) && pos < n; c++) pos += (size_t)snprintf(b + pos, n - pos, ",%d", atomic_load(&r->p[k][i][c]));
        }
    }
}

void rack_load_line(struct os *s, const char *line) {
    struct fx_rack *r = &s->rack;
    for (int k = 0; k < RACK_BUSES; k++) {
        atomic_store(&r->ret[k], 100);
        for (int i = 0; i < RACK_BUS_SLOTS; i++) atomic_store(&r->type[k][i], FX_OFF);
    }
    int format = 0;
    if (line && sscanf(line, "%d", &format) == 1 && format == 1) {
        const char *p = line;
        for (int k = 0; k < RACK_BUSES && (p = strchr(p, ';')); k++) {
            p++;
            int v[1 + RACK_BUS_SLOTS * (1 + RACK_PARAMS)], got = 0;
            const char *q = p;
            while (got < (int)(sizeof v / sizeof *v) && sscanf(q, "%d", &v[got]) == 1) {
                got++;
                q = strpbrk(q, ",;");
                if (!q || *q == ';') break;
                q++;
            }
            if (got) atomic_store(&r->ret[k], clampr(v[0], 0, 100));
            for (int i = 0, at = 1; i < RACK_BUS_SLOTS && at < got; i++) { // type, then its controls
                int ty = v[at++], np = ty > FX_OFF && ty < FX_COUNT ? fx_param_count(ty) : 0;
                for (int c = 0; c < np && at < got; c++, at++) atomic_store(&r->p[k][i][c], fx_param_clamp(ty, c, v[at]));
                if (np && rack_units(s, 0) < RACK_MAX_UNITS) atomic_store(&r->type[k][i], ty);
            }
        }
    }
    rack_routing(s, s->fx_routing);
}
