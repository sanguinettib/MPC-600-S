// Zone Assign (CHOP): a sound divided into zones, each then put on a pad of its own, all
// sharing the one sound. Three ways to divide it:
//   PAD: <Do It>, then a pad starts the sound playing through; each pad hit after that marks
//        where the next zone starts, snapped to the nearest transient unless that is off.
//   REGIONS: 1 to 32 equal zones, whose starts can then be moved.
//   TRANSIENT: a zone at every drum hit, found at once (made for drum breaks): Sensitivity sets
//        how soft a hit counts; the starts can then be moved, and B2 <Delete> takes one out.
// Before they go, the pads play the zones (pad 1 the first, on through the banks), and B2
// <Edit> opens Edit Zones: each zone's start moved, zones put in (B2) or taken out (B1).
// Then the zones go, in order, to a new empty program or into empty pad banks, one-shot,
// with a mute group: by default the first one the destination does not use.
#include "lcd.h"
#include "onset.h"
#include "os.h"
#include "seq.h"
#include <stdio.h>
#include <string.h>

#define ZONE_PAD_VOICE (-4) // the engine pad the sound plays through on
#define WAVE_TOP 64
#define WAVE_H 88
#define SNAP_MS 80          // a hit snaps to a transient this close
#define MIN_ZONE_MS 20      // zones closer than this are one

enum { Z_MODE, Z_SENS, Z_REGIONS, Z_ZONE, Z_START, Z_DEST, Z_MGRP, Z_END };

void zones_defaults(struct os *s) {
    s->zone_mode = ZONE_PAD;
    s->zone_regions = 8;
    s->zone_sens = 5;
    s->zone_aud = -1;
}

static const struct sample *sound(const struct os *s) {
    return s->pads[s->selected].s;
}

// Where zone i ends: where the next starts; the last at its End (K2), else the sound's end.
static int32_t zone_end(const struct os *s, int i) {
    const struct sample *sm = sound(s);
    if (i + 1 < s->zone_count) return s->zone_start[i + 1];
    int32_t frames = sm ? (int32_t)sm->frames : 0;
    return s->zone_end_last > s->zone_start[i] && s->zone_end_last < frames ? s->zone_end_last : frames;
}

static void even_regions(struct os *s) {
    const struct sample *sm = sound(s);
    s->zone_end_last = 0;
    s->zone_count = s->zone_regions;
    for (int i = 0; i < s->zone_count; i++) s->zone_start[i] = sm ? (int32_t)((int64_t)i * sm->frames / s->zone_count) : 0;
    if (s->zone_cur >= s->zone_count) s->zone_cur = 0;
}

// TRANSIENT: a zone at every hit the break detector finds.
static void transient_zones(struct os *s) {
    const struct sample *sm = sound(s);
    s->zone_end_last = 0;
    s->zone_count = sm ? onset_detect_transient(sm, s->zone_start, 0, ZONES_MAX, s->zone_sens > 0 ? s->zone_sens : 1) : 0;
    if (s->zone_cur >= s->zone_count) s->zone_cur = 0;
}

static void find_onsets(struct os *s) {
    const struct sample *sm = sound(s);
    s->zone_nonsets = 0;
    if (!sm || s->zone_sens <= 0) return;
    // Sensitivity 10 needs the smallest rise to count, 1 the largest.
    float rise = 1.1f - 0.09f * (float)s->zone_sens; // 5: about the usual 0.5
    s->zone_nonsets = onset_detect_rise(sm, s->zone_onsets, 256, rise);
}

void zones_open(struct os *s) {
    if (s->screen != OS_ZONES) s->zone_return = s->screen;
    s->screen = OS_ZONES;
    s->cursor_zones = 0;
    s->zone_phase = ZP_SETUP;
    find_onsets(s);
    if (s->zone_mode == ZONE_REGIONS) even_regions(s);
    else if (s->zone_mode == ZONE_TRANSIENT) transient_zones(s);
    else s->zone_count = 0;
}

// The fields the cursor moves over, for the current mode and phase.
static int fields(const struct os *s, int *out) {
    int n = 0;
    if (s->zone_phase == ZP_ASSIGN) {
        out[n++] = Z_DEST;
        out[n++] = Z_MGRP;
        return n;
    }
    if (s->zone_phase == ZP_EDIT) {
        out[n++] = Z_ZONE;
        out[n++] = Z_START;
        out[n++] = Z_END;
        return n;
    }
    out[n++] = Z_MODE;
    if (s->zone_mode == ZONE_PAD) {
        out[n++] = Z_SENS;
    } else if (s->zone_mode == ZONE_TRANSIENT) {
        out[n++] = Z_SENS;
        out[n++] = Z_ZONE;
        out[n++] = Z_START;
    } else {
        out[n++] = Z_REGIONS;
        out[n++] = Z_ZONE;
        out[n++] = Z_START;
    }
    return n;
}

static int bank_empty(const struct os *s, int bank) {
    for (int i = 0; i < 16; i++)
        if (s->pads[bank * 16 + i].s) return 0;
    return 1;
}

// The first mute group the destination's pads do not use, or 0 (OFF) when all are.
static int free_mute_group(const struct os *s, int dest) {
    if (dest == 0) return 1; // a new, empty program
    int used[17] = {0};
    for (int i = 0; i < OS_PADS; i++)
        if (s->pads[i].s && s->pads[i].p.mute_group > 0 && s->pads[i].p.mute_group <= 16) used[s->pads[i].p.mute_group] = 1;
    for (int g = 1; g <= 16; g++)
        if (!used[g]) return g;
    return 0;
}

static void start_assign(struct os *s) {
    s->zone_phase = ZP_ASSIGN;
    s->zone_aud = -1;
    s->zone_dest = 0;
    s->zone_mgrp = free_mute_group(s, 0);
    s->cursor_zones = 0;
    engine_note_off(s->engine, ZONE_PAD_VOICE);
}

// Edit Zones: the selected zone's start, kept between the zone before's start and its own end.
static void set_start(struct os *s, int64_t v) {
    int c = s->zone_cur;
    int32_t lo = c ? s->zone_start[c - 1] + 1 : 0, hi = zone_end(s, c) - 1;
    if (hi < lo) return;
    s->zone_start[c] = (int32_t)(v < lo ? lo : v > hi ? hi : v);
}

// Edit Zones: the selected zone's end: the next zone's start, or the last zone's End.
static void set_end(struct os *s, int64_t v) {
    const struct sample *sm = sound(s);
    int c = s->zone_cur;
    if (!sm) return;
    int32_t lo = s->zone_start[c] + 1, hi = c + 1 < s->zone_count ? zone_end(s, c + 1) - 1 : (int32_t)sm->frames;
    if (hi < lo) return;
    int32_t e = (int32_t)(v < lo ? lo : v > hi ? hi : v);
    if (c + 1 < s->zone_count) s->zone_start[c + 1] = e;
    else s->zone_end_last = e >= (int32_t)sm->frames ? 0 : e;
}

// Edit Zones' K1 (Start) and K2 (End): each turns across the room the point has (from the zone
// before's start to its own end, and so on), taking over once it reaches where the point is.
static void edit_knobs(struct os *s, const struct input *in) {
    const struct sample *sm = sound(s);
    if (!sm || s->zone_count < 1) return;
    if (s->zone_knob_zone != s->zone_cur) s->knob_caught[0] = s->knob_caught[1] = 0, s->zone_knob_zone = s->zone_cur;
    for (int k = 0; k < 2; k++) {
        if (!in->knob_moved[k]) continue;
        int c = s->zone_cur, last = s->knob_last[k], now = in->knob[k];
        s->knob_last[k] = now;
        int32_t lo, hi, v;
        if (k == 0) lo = c ? s->zone_start[c - 1] + 1 : 0, hi = zone_end(s, c) - 1, v = s->zone_start[c];
        else lo = s->zone_start[c] + 1, hi = c + 1 < s->zone_count ? zone_end(s, c + 1) - 1 : (int32_t)sm->frames, v = zone_end(s, c);
        if (hi <= lo) continue;
        if (s->zone_zoom > 0 && last >= 0) { // zoomed: fine steps from where the point is, a 127th of the view
            int64_t w = (int64_t)sm->frames >> s->zone_zoom;
            int step = (int)(w / 127) < 1 ? 1 : (int)(w / 127);
            if (k == 0) set_start(s, (int64_t)v + (int64_t)(now - last) * step);
            else set_end(s, (int64_t)v + (int64_t)(now - last) * step);
            s->knob_caught[k] = 0; // zoomed back out, it catches up again
            s->cursor_zones = k == 0 ? 1 : 2;
            continue;
        }
        int at = (int)((int64_t)(v - lo) * 127 / (hi - lo));
        int pos = os_knob_take(s, &s->knob_caught[k], last, now, at);
        if (pos < 0) continue;
        int64_t to = lo + (int64_t)(hi - lo) * pos / 127;
        if (k == 0) set_start(s, to);
        else set_end(s, to);
        s->cursor_zones = k == 0 ? 1 : 2; // the cursor on what moved
    }
}

static void change(struct os *s, int f, int d) {
    const struct sample *sm = sound(s);
    switch (f) {
    case Z_MODE: // PAD, REGIONS, TRANSIENT
        s->zone_mode = s->zone_mode + d < 0 ? 0 : s->zone_mode + d >= ZONE_MODES ? ZONE_MODES - 1 : s->zone_mode + d;
        if (s->zone_mode == ZONE_REGIONS) even_regions(s);
        else if (s->zone_mode == ZONE_TRANSIENT) transient_zones(s);
        else s->zone_count = 0;
        break;
    case Z_SENS: { // TRANSIENT: 1..10, no OFF
        int lo = s->zone_mode == ZONE_TRANSIENT ? 1 : 0;
        s->zone_sens = s->zone_sens + d < lo ? lo : s->zone_sens + d > 10 ? 10 : s->zone_sens + d;
        find_onsets(s);
        if (s->zone_mode == ZONE_TRANSIENT) transient_zones(s);
        break;
    }
    case Z_REGIONS:
        s->zone_regions = s->zone_regions + d < 1 ? 1 : s->zone_regions + d > 32 ? 32 : s->zone_regions + d;
        even_regions(s);
        break;
    case Z_ZONE: s->zone_cur = (s->zone_cur + d % s->zone_count + s->zone_count) % s->zone_count; break;
    case Z_START: {
        int transient = s->zone_mode == ZONE_TRANSIENT || s->zone_phase == ZP_EDIT; // the first zone movable too; a ms a click
        if (!sm || (s->zone_cur == 0 && !transient)) break; // the first zone always starts at the start
        int step = transient ? sm->rate / 1000 : sm->frames / 304; // TRANSIENT: a millisecond a click, to set a hit exactly
        if (step < 1) step = 1;
        set_start(s, s->zone_start[s->zone_cur] + (int64_t)d * step);
        break;
    }
    case Z_END: { // Edit Zones: the next zone's start, or the last zone's End; a ms a click
        if (!sm) break;
        int step = sm->rate / 1000 < 1 ? 1 : sm->rate / 1000;
        set_end(s, zone_end(s, s->zone_cur) + (int64_t)d * step);
        break;
    }
    case Z_DEST: { // a new program, or one of the banks with nothing on it
        int dest = s->zone_dest;
        for (int tries = 0; tries < OS_BANKS + 1; tries++) {
            dest = (dest + (d > 0 ? 1 : OS_BANKS)) % (OS_BANKS + 1);
            if (dest == 0 || bank_empty(s, dest - 1)) break;
        }
        s->zone_dest = dest;
        s->zone_mgrp = free_mute_group(s, dest);
        break;
    }
    case Z_MGRP: s->zone_mgrp = s->zone_mgrp + d < 0 ? 0 : s->zone_mgrp + d > 16 ? 16 : s->zone_mgrp + d; break;
    }
}

// The zones, in order, onto the destination: each a pad of its own on the one sound.
static void assign(struct os *s, struct ui *u) {
    struct sample *sm = s->pads[s->selected].s;
    if (!sm || s->zone_count < 1) return;
    char base[40], name[40], msg[40];
    snprintf(base, sizeof base, "%s", s->pads[s->selected].name);
    os_undo_save(s, "Zone Assign");
    int first, room;
    if (s->zone_dest == 0) {
        int to = -1;
        for (int p = 0; p < OS_PROGRAMS && to < 0; p++)
            if (!os_program_sounds(s, p)) to = p;
        if (to < 0) {
            os_toast(s, u, "No empty program");
            return;
        }
        sm->refs++; // held while the program changes under it
        pthread_mutex_lock(&s->seq.lock);
        s->seq.sequence[s->seq.current].track[s->seq.track].kit = to;
        pthread_mutex_unlock(&s->seq.lock);
        os_set_program(s, to);
        first = 0, room = OS_PADS;
        snprintf(msg, sizeof msg, "%d zones: Program %02d", s->zone_count, to + 1);
    } else {
        sm->refs++;
        first = (s->zone_dest - 1) * 16, room = 0;
        for (int b = s->zone_dest - 1; b < OS_BANKS && bank_empty(s, b); b++) room += 16; // on into empty banks
        snprintf(msg, sizeof msg, "%d zones: Bank %c", s->zone_count < room ? s->zone_count : room, 'A' + s->zone_dest - 1);
    }
    int n = s->zone_count < room ? s->zone_count : room;
    for (int i = 0; i < n; i++) {
        int slot = first + i;
        snprintf(name, sizeof name, "%.30s-%02d", base, i + 1);
        os_pad_load_over(s, slot, sm, name);
        struct pad_params *p = &s->pads[slot].p;
        p->start = s->zone_start[i];
        p->end = zone_end(s, i);
        p->loop = p->start;
        p->gate = 0; // Note On off: a zone plays through, however short the hit
        p->mute_group = s->zone_mgrp;
        os_pad_push(s, slot);
    }
    if (--sm->refs <= 0) engine_retire(s->engine, sm); // the hold above
    if (n < s->zone_count) snprintf(msg, sizeof msg, "Only %d of %d zones fit", n, s->zone_count);
    os_toast(s, u, msg);
    s->selected = first;
    s->zone_phase = ZP_SETUP;
    s->zone_count = 0;
    if (s->zone_mode == ZONE_REGIONS) even_regions(s);
    else if (s->zone_mode == ZONE_TRANSIENT) transient_zones(s);
}

// Where the sound playing through is now, in its frames: the time since it started, less
// the delay before it is heard, so a hit lands where the sound was when it was heard.
static int32_t play_position(const struct os *s) {
    const struct sample *sm = sound(s);
    long long heard = atomic_load(&s->engine->clock) - s->zone_clock0 - (s->rec.latency > 0 ? s->rec.latency : 424);
    if (heard < 0) heard = 0;
    return (int32_t)(heard * sm->rate / ENGINE_RATE);
}

// Zone i played through once, on the voice the sound plays through on.
static void zone_audition(struct os *s, int i) {
    const struct sample *sm = sound(s);
    if (!sm || i < 0 || i >= s->zone_count) return;
    struct pad_params p;
    memset(&p, 0, sizeof p);
    p.start = s->zone_start[i];
    p.end = zone_end(s, i);
    p.loop = p.start;
    p.volume = 100;
    p.cutoff = 100;
    p.mono = 1;
    engine_note_off(s->engine, ZONE_PAD_VOICE);
    engine_note_on(s->engine, ZONE_PAD_VOICE, 127, sm, &p);
    s->zone_clock0 = atomic_load(&s->engine->clock);
    s->zone_aud = i;
}

// Where the zone being played is, in the sound's frames, or -1 when it has played out.
static int32_t audition_position(const struct os *s) {
    const struct sample *sm = sound(s);
    int i = s->zone_aud;
    if (!sm || i < 0 || i >= s->zone_count) return -1;
    long long heard = atomic_load(&s->engine->clock) - s->zone_clock0 - (s->rec.latency > 0 ? s->rec.latency : 424);
    if (heard < 0) heard = 0;
    int64_t at = s->zone_start[i] + heard * sm->rate / ENGINE_RATE;
    int32_t end = zone_end(s, i);
    return at < end ? (int32_t)at : -1;
}

// Edit Zones' B2 <Insert>: the selected zone split in two at its middle, the new one selected.
static int insert_zone(struct os *s) {
    const struct sample *sm = sound(s);
    int c = s->zone_cur;
    if (!sm || s->zone_count >= ZONES_MAX || c < 0 || c >= s->zone_count) return 0;
    int32_t a = s->zone_start[c], b = zone_end(s, c);
    if (b - a < 2 * (MIN_ZONE_MS * sm->rate / 1000)) return 0;
    memmove(&s->zone_start[c + 2], &s->zone_start[c + 1], (size_t)(s->zone_count - c - 1) * sizeof s->zone_start[0]);
    s->zone_start[c + 1] = a + (b - a) / 2;
    s->zone_count++;
    s->zone_cur = c + 1;
    return 1;
}

// Edit Zones' B1 <Delete>: the selected zone's start taken out, so it joins the one before.
static void delete_zone(struct os *s) {
    int c = s->zone_cur;
    if (s->zone_count <= 1 || c < 0 || c >= s->zone_count) return;
    if (c == 0) s->zone_start[1] = s->zone_start[0]; // the first: the second now starts where it did
    memmove(&s->zone_start[c], &s->zone_start[c + 1], (size_t)(s->zone_count - c - 1) * sizeof s->zone_start[0]);
    s->zone_count--;
    if (s->zone_cur >= s->zone_count) s->zone_cur = s->zone_count - 1;
}

int zones_pad(struct os *s, struct ui *u, int slot) {
    (void)u; // while marking, which pad does not matter: zones go out in order
    if (s->screen != OS_ZONES) return 0;
    const struct sample *sm = sound(s);
    if (s->zone_phase == ZP_WAIT && sm) { // the first hit starts the sound, and the first zone
        struct pad_params p;
        memset(&p, 0, sizeof p);
        p.end = sm->frames;
        p.volume = 100;
        p.cutoff = 100;
        p.mono = 1;
        engine_note_on(s->engine, ZONE_PAD_VOICE, 127, sm, &p);
        s->zone_clock0 = atomic_load(&s->engine->clock);
        s->zone_start[0] = 0;
        s->zone_count = 1;
        s->zone_end_last = 0;
        s->zone_phase = ZP_PLAY;
        return 1;
    }
    if (s->zone_phase == ZP_PLAY && sm) { // each later hit: a new zone, snapped to a transient
        int32_t at = play_position(s), best = -1;
        int32_t snap = SNAP_MS * sm->rate / 1000;
        for (int i = 1; i < s->zone_nonsets; i++) {
            int32_t o = s->zone_onsets[i], dist = o > at ? o - at : at - o;
            if (dist <= snap && (best < 0 || dist < (best > at ? best - at : at - best))) best = o;
        }
        if (best >= 0) at = best;
        int32_t last = s->zone_start[s->zone_count - 1];
        if (at - last >= MIN_ZONE_MS * sm->rate / 1000 && at < sm->frames && s->zone_count < ZONES_MAX)
            s->zone_start[s->zone_count++] = at;
        return 1;
    }
    if (s->zone_phase == ZP_ASSIGN || s->zone_phase == ZP_EDIT) { // a pad plays its zone: pad 1 the first
        if (sm && slot >= 0 && slot < s->zone_count) {
            s->zone_cur = slot;
            zone_audition(s, slot);
        }
        return 1;
    }
    return 0; // setting up: a pad picks the sound, as anywhere
}

static void value(const struct os *s, int f, char *b, size_t n) {
    const struct sample *sm = sound(s);
    switch (f) {
    case Z_MODE: snprintf(b, n, " %s ", s->zone_mode == ZONE_PAD ? "PAD" : s->zone_mode == ZONE_REGIONS ? "REGIONS" : "TRANSIENT"); break;
    case Z_SENS:
        if (s->zone_sens <= 0) snprintf(b, n, " OFF ");
        else snprintf(b, n, " %d ", s->zone_sens);
        break;
    case Z_REGIONS: snprintf(b, n, " %d ", s->zone_regions); break;
    case Z_ZONE: snprintf(b, n, " %d ", s->zone_cur + 1); break;
    case Z_START: {
        long units = sm && sm->rate > 0 ? (long)((int64_t)s->zone_start[s->zone_cur] * 100000 / sm->rate) : 0;
        snprintf(b, n, " %03ld.%03ld.%02ld ", units / 100000 % 1000, units / 100 % 1000, units % 100);
        break;
    }
    case Z_END: {
        long units = sm && sm->rate > 0 ? (long)((int64_t)zone_end(s, s->zone_cur) * 100000 / sm->rate) : 0;
        snprintf(b, n, " %03ld.%03ld.%02ld ", units / 100000 % 1000, units / 100 % 1000, units % 100);
        break;
    }
    case Z_DEST:
        if (s->zone_dest == 0) snprintf(b, n, " NEW PROGRAM ");
        else snprintf(b, n, " BANK %c ", 'A' + s->zone_dest - 1);
        break;
    case Z_MGRP:
        if (s->zone_mgrp == 0) snprintf(b, n, " OFF ");
        else snprintf(b, n, " %d ", s->zone_mgrp);
        break;
    }
}

static const char *label(int f) {
    static const char *const l[] = {"Mode:", "Sensitivity:", "Regions:", "Zone:", "Start:", "Assign to:", "Mute Grp:", "End:"};
    return l[f];
}

// Edit Zones' view: the frames shown, from *w0 over *width; zoomed, centred on the point the
// cursor is on (Start or End), even near the ends. Elsewhere the whole sound.
static void view(const struct os *s, const struct sample *sm, int64_t *w0, int64_t *width) {
    int64_t frames = sm->frames, w = frames;
    *w0 = 0;
    if (s->zone_phase == ZP_EDIT && s->zone_zoom > 0 && s->zone_count > 0) {
        w = frames >> s->zone_zoom;
        if (w < OS_WAVE_W / 2) w = OS_WAVE_W / 2;
        if (w > frames) w = frames;
        int c = s->zone_cur < s->zone_count ? s->zone_cur : 0;
        int64_t focus = s->cursor_zones == 2 ? zone_end(s, c) : s->zone_start[c];
        if (w < frames) *w0 = focus - w / 2;
    }
    *width = w;
}

static void draw_wave(struct ui *u, const struct os *s) {
    const struct os_pad *pad = &s->pads[s->selected];
    const struct sample *sm = pad->s;
    if (!sm) {
        lcd_center(u, 6, "Press pad to select sample");
        return;
    }
    int64_t w0, width, frames = sm->frames;
    view(s, sm, &w0, &width);
    int mid = WAVE_TOP + WAVE_H / 2, scale = 2; // drawn at half height
    for (int x = 0; x < OS_WAVE_W; x += 2) {
        int lo, hi;
        if (width == frames) {
            lo = pad->lo[x], hi = pad->hi[x];
        } else {
            int64_t a = w0 + (int64_t)x * width / OS_WAVE_W, b = w0 + (int64_t)(x + 2) * width / OS_WAVE_W;
            if (b <= 0 || a >= frames) continue; // before the sound starts or after it ends: blank
            os_column_peaks(sm, a, b, &lo, &hi);
        }
        for (int y = mid - hi / scale & ~1; y <= mid - lo / scale; y += 2) lcd_dot(u, 8 + x, y, LCD_FG);
    }
#define XPOS(f) ((int)(((int64_t)(f) - w0) * OS_WAVE_W / width) & ~1)
#define SHOWN(x) ((x) >= 0 && (x) < OS_WAVE_W)
    for (int i = 0; i < s->zone_count; i++) { // zone starts: dashed, the selected one solid
        int x = XPOS(s->zone_start[i]), solid = (s->zone_mode != ZONE_PAD || s->zone_phase >= ZP_ASSIGN) && i == s->zone_cur;
        if (!SHOWN(x)) continue;
        for (int y = WAVE_TOP; y < WAVE_TOP + WAVE_H; y += 2)
            if (solid || (y / 2) % 3 != 2) lcd_dot(u, 8 + x, y, LCD_FG);
    }
    if (s->zone_count && s->zone_end_last > 0) { // the last zone cut short (K2): its end dashed
        int x = XPOS(zone_end(s, s->zone_count - 1));
        if (SHOWN(x))
            for (int y = WAVE_TOP; y < WAVE_TOP + WAVE_H; y += 2)
                if ((y / 2) % 3 != 2) lcd_dot(u, 8 + x, y, LCD_FG);
    }
    if (s->zone_phase == ZP_PLAY) { // the play position, as a bar above the waveform
        int x = XPOS(play_position(s));
        if (SHOWN(x))
            for (int y = WAVE_TOP - 6; y < WAVE_TOP; y += 2) lcd_dot(u, 8 + x, y, LCD_FG);
    } else if (s->zone_phase >= ZP_ASSIGN) { // a zone a pad played: a line where it is
        int32_t head = audition_position(s);
        if (head >= 0 && SHOWN(XPOS(head))) os_draw_playhead(u, 8 + XPOS(head), WAVE_TOP, WAVE_H);
    } else { // a zone, or the pad, played: a line where it is
        int64_t head = os_playhead(s);
        if (head >= 0 && head < frames) os_draw_playhead(u, 8 + XPOS(head), WAVE_TOP, WAVE_H);
    }
    for (int i = 1; i < s->zone_nonsets; i++) // transients: a tick under the waveform
        if (SHOWN(XPOS(s->zone_onsets[i]))) lcd_dot(u, 8 + XPOS(s->zone_onsets[i]), WAVE_TOP + WAVE_H + 2, LCD_FG);
    if (width < frames) { // zoomed: how far, by the pad's name
        char z[8];
        snprintf(z, sizeof z, "x%d", 1 << s->zone_zoom);
        lcd_text(u, LCD_COLS - (int)strlen(z), 3, z);
    }
#undef SHOWN
#undef XPOS
}

void zones_frame(struct os *s, struct ui *u, const struct input *in) {
    const struct sample *sm = sound(s);
    int list[8], n;
    if (s->zone_phase == ZP_PLAY) {
        long long played = atomic_load(&s->engine->clock) - s->zone_clock0;
        if (!sm || played * sm->rate / ENGINE_RATE >= sm->frames + (s->rec.latency > 0 ? s->rec.latency : 424) ||
            input_down(in, IN_B1))
            start_assign(s); // played through, or <Stop>
        ui_wake(u, 30);
    } else if (s->zone_phase == ZP_WAIT) {
        if (input_down(in, IN_B1)) s->zone_phase = ZP_SETUP;
    } else if (s->zone_phase == ZP_ASSIGN) {
        if (input_down(in, IN_B1)) { // <Cancel>
            engine_note_off(s->engine, ZONE_PAD_VOICE);
            s->zone_phase = ZP_SETUP;
            if (s->zone_mode == ZONE_PAD) s->zone_count = 0;
        } else if (input_down(in, IN_B2) && s->zone_count > 0) { // <Edit>: Edit Zones
            s->zone_phase = ZP_EDIT;
            s->cursor_zones = 1; // on Start:
            s->zone_knob_zone = -1; // K1 and K2 catch up again
            if (s->zone_cur >= s->zone_count) s->zone_cur = 0;
        } else if (input_down(in, IN_B3)) {
            engine_note_off(s->engine, ZONE_PAD_VOICE);
            assign(s, u);
        }
    } else if (s->zone_phase == ZP_EDIT) {
        if (in->shift && (input_down(in, IN_B1) || input_down(in, IN_B2))) { // SHIFT+B1 zoom in, SHIFT+B2 out
            if (input_down(in, IN_B1) && s->zone_zoom < OS_ZOOM_MAX) s->zone_zoom++;
            if (input_down(in, IN_B2) && s->zone_zoom > 0) s->zone_zoom--;
            s->knob_caught[0] = s->knob_caught[1] = 0;
            char msg[24];
            snprintf(msg, sizeof msg, "Zoom: x%d", 1 << s->zone_zoom);
            os_toast(s, u, msg);
        } else if (input_down(in, IN_B1)) delete_zone(s); // <Delete>
        else if (input_down(in, IN_B2) && !insert_zone(s)) os_toast(s, u, s->zone_count >= ZONES_MAX ? "No room for more zones" : "Zone too short to split");
        else if (input_down(in, IN_B3)) { // <Done>: back to where they go
            s->zone_phase = ZP_ASSIGN;
            s->cursor_zones = 0;
        }
    } else { // setting up
        static const struct sample *seen;
        if (sm != seen) { // another sound picked with a pad
            seen = sm;
            find_onsets(s);
            if (s->zone_mode == ZONE_REGIONS) even_regions(s);
            else if (s->zone_mode == ZONE_TRANSIENT) transient_zones(s);
        }
        if (input_down(in, IN_B2) && s->zone_mode == ZONE_TRANSIENT && s->zone_count > 1) { // <Delete>: a false hit out
            int c = s->zone_cur;
            memmove(&s->zone_start[c], &s->zone_start[c + 1], (size_t)(s->zone_count - c - 1) * sizeof s->zone_start[0]);
            s->zone_count--;
            if (s->zone_cur >= s->zone_count) s->zone_cur = s->zone_count - 1;
        }
        if (input_down(in, IN_B3) && sm) {
            if (s->zone_mode == ZONE_PAD) s->zone_phase = ZP_WAIT;
            else start_assign(s);
        }
    }
    n = fields(s, list);
    if (s->cursor_zones >= n) s->cursor_zones = 0;
    int editing = s->zone_phase == ZP_SETUP || s->zone_phase == ZP_ASSIGN || s->zone_phase == ZP_EDIT;
    if (editing) {
        // Start and End own both wheel speeds in either preference. Push to change field.
        int point = s->zone_phase == ZP_EDIT && (list[s->cursor_zones] == Z_START || list[s->cursor_zones] == Z_END);
        int d = input_down(in, IN_PLUS) - input_down(in, IN_MINUS);
        if (point && !in->encoder_press) {
            d += in->encoder;
            if (in->shift) d *= 10;
        } else {
            s->cursor_zones = os_cursor_step(s, in, s->cursor_zones, n);
            d += os_wheel_value(s, in);
        }
        if (d && (sm || s->zone_phase == ZP_ASSIGN)) change(s, list[s->cursor_zones], d);
        if (s->zone_phase == ZP_EDIT) edit_knobs(s, in);
    }

    char line[LCD_COLS + 8];
    if (s->zone_phase == ZP_ASSIGN) {
        lcd_text(u, 0, KEY_ROW, "<Cancel>");
        lcd_text(u, 10, KEY_ROW, "<Edit>");
        lcd_text(u, 19, KEY_ROW, "<Do It>");
    } else if (s->zone_phase == ZP_EDIT && in->shift) { // SHIFT held: the zoom keys
        lcd_text(u, 0, KEY_ROW, "<Zoom +>");
        lcd_text(u, 9, KEY_ROW, "<Zoom ->");
        lcd_text(u, 20, KEY_ROW, "<Done>");
    } else if (s->zone_phase == ZP_EDIT) {
        lcd_text(u, 0, KEY_ROW, "<Delete>");
        lcd_text(u, 9, KEY_ROW, "<Insert>");
        lcd_text(u, 20, KEY_ROW, "<Done>");
    } else if (s->zone_phase == ZP_PLAY) {
        lcd_text(u, 0, KEY_ROW, "<Stop>");
    } else if (s->zone_phase == ZP_WAIT) {
        lcd_text(u, 0, KEY_ROW, "<Cancel>");
    } else {
        if (s->zone_mode == ZONE_TRANSIENT) lcd_text(u, 9, KEY_ROW, "<Delete>");
        lcd_text(u, 19, KEY_ROW, "<Do It>");
    }
    lcd_rule(u, TITLE_ROW, s->zone_phase == ZP_EDIT ? "Edit Zones" : "Zone Assign");
    snprintf(line, sizeof line, "Pad:%c%02d %.13s", 'A' + s->selected / 16, s->selected % 16 + 1,
             sm ? s->pads[s->selected].name : "(empty)");
    lcd_text(u, 0, 3, line);
    draw_wave(u, s);
    snprintf(line, sizeof line, "%d zones", s->zone_count);
    lcd_rule(u, 10, s->zone_count ? line : 0);
    for (int i = 0; i < n; i++) { // one a row, but Zone: and Start: share the third
        char b[LCD_COLS + 1];
        int side = list[i] == Z_START || list[i] == Z_END; // beside Zone:, Start: over End:
        int row = 11 + (side ? i - 1 : i), x = list[i] == Z_START ? 8 : list[i] == Z_END ? 10 : 0;
        int col = x + (int)strlen(label(list[i]));
        lcd_text(u, x, row, label(list[i]));
        value(s, list[i], b, sizeof b);
        if (editing && i == s->cursor_zones) lcd_inverse(u, col, row, b);
        else lcd_text(u, col, row, b);
    }
    if (s->zone_phase == ZP_WAIT) {
        lcd_inverse(u, 0, 5, " Press a pad to start the ");
        lcd_inverse(u, 0, 6, " sound; pads mark zones   ");
    }
    if (s->zone_phase == ZP_PLAY) ui_wake(u, 30);
    if (s->zone_phase == ZP_ASSIGN && s->zone_count) lcd_text(u, 0, 13, "Pads play the zones"); // under Mute Grp:
    if (s->zone_phase == ZP_EDIT) {
        lcd_text(u, 0, 13, "K1 Start K2 End Pads play");
    }
    lcd_rule(u, BOTTOM_ROW, 0);
}
