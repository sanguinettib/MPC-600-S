#include "engine.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.14159265358979f
#define SQRT2 1.41421356f
#define MIN_RELEASE_MS 5
#define FADE_FRAMES 132 // 3 ms, so a cut voice does not click
#define SILENT 0.001f

enum { V_FREE, V_ATTACK, V_HOLD, V_DECAY, V_RELEASE };

static void elog(struct engine *e, int kind, int pad, int key, int a, int b) {
    unsigned n = atomic_load_explicit(&e->log_n, memory_order_relaxed);
    e->log[n % ENGINE_LOG] = (struct engine_log){atomic_load_explicit(&e->clock, memory_order_relaxed), kind, pad, key, a, b};
    atomic_store_explicit(&e->log_n, n + 1, memory_order_release);
}

struct sample *sample_new(int32_t frames, int channels, int rate) {
    if (frames <= 0 || channels < 1 || channels > 2 || rate <= 0) return 0;
    struct sample *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->data = malloc((size_t)frames * (size_t)channels * sizeof(float));
    if (!s->data) {
        free(s);
        return 0;
    }
    s->frames = frames;
    s->channels = channels;
    s->rate = rate;
    return s;
}

void sample_free(struct sample *s) {
    if (!s) return;
    free(s->data);
    free(s);
}

#define CLICK_FRAMES 1300 // 30 ms

static float click_data[2][CLICK_FRAMES];
static struct sample click_sample[2];

// The MPC3000's click, rebuilt from its shape as measured from the emulated MPC3000: a
// straight ramp up over 1.08 ms that stops dead, smoothed by its output filter (a 2-pole
// low-pass near 5.5 kHz, which gives the small undershoot). The first beat of a bar is
// the same click about 4.1 times louder.
#define CLICK_RAMP_MS 1.083f
#define CLICK_FILTER_HZ 5500.0f
#define CLICK_FILTER_Q 0.8f
#define CLICK_ACCENT 1.0f // the accent peaks at full scale
#define CLICK_RATIO 4.1f

static void make_clicks(void) {
    static int made;
    if (made) return;
    made = 1;
    int ramp = (int)(CLICK_RAMP_MS * ENGINE_RATE / 1000.0f + 0.5f);
    float g = tanf(PI * CLICK_FILTER_HZ / ENGINE_RATE), k = 1.0f / CLICK_FILTER_Q;
    float shape[CLICK_FRAMES], s1 = 0, s2 = 0, top = 0;
    for (int i = 0; i < CLICK_FRAMES; i++) {
        float x = i < ramp ? (float)(i + 1) / (float)ramp : 0.0f;
        float h = 1.0f / (1.0f + g * (g + k));
        float hp = h * (x - (g + k) * s1 - s2);
        float bp = g * hp + s1;
        float lp = g * bp + s2;
        s1 = g * hp + bp;
        s2 = g * bp + lp;
        shape[i] = lp;
        if (fabsf(lp) > top) top = fabsf(lp);
    }
    for (int a = 0; a < 2; a++) {
        float level = a ? CLICK_ACCENT : CLICK_ACCENT / CLICK_RATIO;
        for (int i = 0; i < CLICK_FRAMES; i++) click_data[a][i] = shape[i] / top * level;
        click_sample[a] = (struct sample){.data = click_data[a], .frames = CLICK_FRAMES, .channels = 1, .rate = ENGINE_RATE};
    }
}

void engine_init(struct engine *e) {
    memset(e, 0, sizeof *e);
    reader_init();
    atomic_store(&e->reader_clock, 40000);
    atomic_store(&e->reader_bits, 12);
    atomic_store(&e->fx_pad, -1);
    for (int i = 0; i < ENGINE_SLOTS; i++) atomic_store(&e->play_pos[i], -1);
    make_clicks();
    e->click[0] = &click_sample[0];
    e->click[1] = &click_sample[1];
}

void engine_set_reader(struct engine *e, int mode, int clock_hz, int bits) {
    if (clock_hz >= READER_CLOCK_MIN && clock_hz <= READER_CLOCK_MAX) atomic_store_explicit(&e->reader_clock, clock_hz, memory_order_relaxed);
    if (bits >= READER_BITS_MIN && bits <= 16) atomic_store_explicit(&e->reader_bits, bits, memory_order_relaxed);
    if (mode >= 0 && mode < READER_MODES) atomic_store_explicit(&e->reader, mode, memory_order_relaxed);
}

void engine_set_machine(struct engine *e, int in_filter, int noise_db, int out_filter, int compand, int hiss_db, int emph, int interp) {
    atomic_store_explicit(&e->machine_interp, interp != 0, memory_order_relaxed);
    atomic_store_explicit(&e->machine_emph, emph != 0, memory_order_relaxed);
    if (hiss_db == 0 || (hiss_db >= MACHINE_NOISE_MIN && hiss_db <= MACHINE_NOISE_MAX)) atomic_store_explicit(&e->machine_hiss, hiss_db, memory_order_relaxed);
    if (in_filter >= 0 && in_filter < MACHINE_INS) atomic_store_explicit(&e->machine_in, in_filter, memory_order_relaxed);
    if (noise_db == 0 || (noise_db >= MACHINE_NOISE_MIN && noise_db <= MACHINE_NOISE_MAX)) atomic_store_explicit(&e->machine_noise, noise_db, memory_order_relaxed);
    atomic_store_explicit(&e->machine_out, out_filter != 0, memory_order_relaxed);
    atomic_store_explicit(&e->machine_compand, compand != 0, memory_order_relaxed);
}

void engine_copy_reader(struct engine *to, const struct engine *from) {
    engine_set_reader(to, atomic_load(&from->reader), atomic_load(&from->reader_clock), atomic_load(&from->reader_bits));
    engine_set_machine(to, atomic_load(&from->machine_in), atomic_load(&from->machine_noise), atomic_load(&from->machine_out), atomic_load(&from->machine_compand),
                       atomic_load(&from->machine_hiss), atomic_load(&from->machine_emph),
                       atomic_load(&from->machine_interp));
}

void engine_set_click(struct engine *e, int accent, const struct sample *s) {
    if (s) e->click[accent ? 1 : 0] = s;
}

int engine_set_pad(struct engine *e, int pad, const struct sample *s, const struct pad_params *p) {
    struct event ev = {.type = EV_SET_PAD, .pad = pad, .s = s};
    if (p) ev.p = *p;
    return engine_send(e, &ev);
}

int engine_send(struct engine *e, const struct event *ev) {
    unsigned head = atomic_load_explicit(&e->head, memory_order_relaxed);
    unsigned tail = atomic_load_explicit(&e->tail, memory_order_acquire);
    if (head - tail >= ENGINE_RING) return -1;
    e->ring[head % ENGINE_RING] = *ev;
    atomic_store_explicit(&e->head, head + 1, memory_order_release);
    return 0;
}

int engine_note_on(struct engine *e, int pad, int vel, const struct sample *s, const struct pad_params *p) {
    struct event ev = {.type = EV_ON, .pad = pad, .vel = vel, .s = s, .p = *p};
    return engine_send(e, &ev);
}

int engine_note_off(struct engine *e, int pad) {
    return engine_note_off_key(e, pad, ENGINE_KEY_ANY);
}

int engine_note_on_key(struct engine *e, int pad, int vel, int key, const struct sample *s, const struct pad_params *p) {
    struct event ev = {.type = EV_ON, .pad = pad, .vel = vel, .key = key, .s = s, .p = *p};
    return engine_send(e, &ev);
}

static int level_cut(int level) {
    return 100 - (level < 0 ? 0 : level > 100 ? 100 : level);
}

int engine_note_on_layers(struct engine *e, int pad, int vel, int key, const struct sample *s, const struct sample *s2,
                          const struct pad_params *p, int track, int level, int pan) {
    struct event ev = {.type = EV_ON, .pad = pad, .vel = vel, .key = key, .s = s, .s2 = s2, .p = *p,
                       .track = track, .track_cut = level_cut(level), .track_pan = pan};
    return engine_send(e, &ev);
}

int engine_track_eq(struct engine *e, int track, int on, const float c[3][5]) {
    struct event ev = {.type = EV_EQ, .track = track, .track_cut = on};
    if (c) memcpy(ev.eq, c, sizeof ev.eq);
    return engine_send(e, &ev);
}

int engine_track_sends(struct engine *e, int track, const unsigned char *levels) {
    struct event ev = {.type = EV_SEND, .track = track};
    for (int i = 0; i < ENGINE_SENDS; i++) ev.eq[i / 5][i % 5] = levels[i] / 100.0f;
    return engine_send(e, &ev);
}

int engine_play_pos(struct engine *e, int pad) {
    if (!e || pad < 0 || pad >= ENGINE_SLOTS) return -1;
    return atomic_load_explicit(&e->play_pos[pad], memory_order_relaxed);
}

int engine_track_mix(struct engine *e, int track, int level, int pan) {
    struct event ev = {.type = EV_MIX, .track = track, .track_cut = level_cut(level), .track_pan = pan};
    return engine_send(e, &ev);
}

int engine_set_pad_layers(struct engine *e, int pad, const struct sample *s, const struct sample *s2,
                          const struct pad_params *p) {
    struct event ev = {.type = EV_SET_PAD, .pad = pad, .s = s, .s2 = s2};
    if (p) ev.p = *p;
    return engine_send(e, &ev);
}

// A note-off is never dropped, or its note would hold forever: with the ring full (a burst of
// pad updates, say), it waits for the audio thread to make room, up to a quarter second.
int engine_note_off_key(struct engine *e, int pad, int key) {
    struct event ev = {.type = EV_OFF, .pad = pad, .key = key};
    for (int tries = 0; tries < 250; tries++) {
        if (engine_send(e, &ev) == 0) return 0;
        struct timespec t = {0, 1000000};
        nanosleep(&t, 0);
    }
    return engine_send(e, &ev);
}

void engine_set_bend(struct engine *e, int value) {
    atomic_store_explicit(&e->bend, value < -8192 ? -8192 : value > 8191 ? 8191 : value, memory_order_relaxed);
}

void engine_set_mod(struct engine *e, int value) {
    atomic_store_explicit(&e->mod, value < 0 ? 0 : value > 127 ? 127 : value, memory_order_relaxed);
}

int engine_update(struct engine *e, int pad, const struct pad_params *p) {
    struct event ev = {.type = EV_UPDATE, .pad = pad, .p = *p};
    return engine_send(e, &ev);
}

int engine_kill_all(struct engine *e) {
    struct event ev = {.type = EV_KILL_ALL};
    return engine_send(e, &ev);
}

int engine_set_inserts(struct engine *e, const int *tracks) {
    struct event ev = {.type = EV_INSERTS};
    for (int i = 0; i < ENGINE_INSERTS; i++) ev.ins[i] = tracks[i];
    return engine_send(e, &ev);
}

// The key map goes into a staging copy (one the audio thread has finished with), and the
// event points the audio thread at it. With every copy still in flight, it waits for one, up
// to a quarter second.
int engine_set_keymap(struct engine *e, int slot, int at, const struct keymap *km) {
    struct event ev = {.type = EV_KEYMAP, .pad = slot, .key = km ? at : -1};
    if (km) {
        int free_at = -1;
        for (int tries = 0; tries < 250 && free_at < 0; tries++) {
            uint32_t ack = atomic_load_explicit(&e->km_ack, memory_order_acquire);
            for (int i = 0; i < ENGINE_KM_STAGE && free_at < 0; i++)
                if (!e->km_stage_seq[i] || (int32_t)(ack - e->km_stage_seq[i]) >= 0) free_at = i;
            if (free_at < 0) {
                struct timespec t = {0, 1000000};
                nanosleep(&t, 0);
            }
        }
        if (free_at < 0) return -1;
        e->km_stage[free_at] = *km;
        ev.km = &e->km_stage[free_at];
        ev.seq = ++e->km_seq;
        e->km_stage_seq[free_at] = ev.seq;
    }
    return engine_send(e, &ev);
}

void engine_retire(struct engine *e, struct sample *s) {
    if (!s) return;
    int slot = -1;
    for (int i = 0; i < ENGINE_RETIRE_MAX && slot < 0; i++)
        if (!e->retired[i].s) slot = i;
    if (slot < 0) return;
    uint32_t seq = ++e->retire_seq;
    struct event ev = {.type = EV_RETIRE, .seq = seq, .s = s};
    if (engine_send(e, &ev) != 0) return;
    e->retired[slot].s = s;
    e->retired[slot].seq = seq;
}

void engine_reap(struct engine *e) {
    uint32_t ack = atomic_load_explicit(&e->retire_ack, memory_order_acquire);
    for (int i = 0; i < ENGINE_RETIRE_MAX; i++) {
        if (e->retired[i].s && (int32_t)(ack - e->retired[i].seq) >= 0) {
            sample_free(e->retired[i].s);
            e->retired[i].s = 0;
        }
    }
}

static float env_coef(int ms) {
    if (ms < 1) ms = 1;
    return (float)exp(log(SILENT) / ((double)ms * ENGINE_RATE / 1000.0));
}

static void start_fade(struct voice *v) {
    if (v->stage != V_FREE) v->fading = 1;
}

static void start_release(struct voice *v) {
    if (v->stage == V_FREE || v->stage == V_RELEASE) return;
    int r = v->p.synth ? v->p.release_ms : v->p.decay_ms;
    int ms = r > MIN_RELEASE_MS ? r : MIN_RELEASE_MS;
    v->release_coef = env_coef(ms);
    v->stage = V_RELEASE;
}

// What the second layer plays: the sound's settings with the layer's level, tuning and trim.
static void layer2_params(const struct pad_params *p, struct pad_params *o) {
    *o = *p;
    o->volume = p->l2_volume;
    o->semi = p->l2_semi;
    o->fine = p->l2_fine;
    o->start = p->l2_start;
    o->end = p->l2_end;
    o->loop = p->l2_loop;
    o->loop_on = p->l2_loop_on;
}

// layer: the second layer of a note already started, so it cuts nothing and leaves portamento be.
static struct voice *start_voice(struct engine *e, const struct event *ev, int offset, int layer) {
    if (!ev->s) return 0;
    const struct pad_params *p = &ev->p;
    // A slide: the voice of this pad playing the note slid from goes on to the new key, gliding
    // there. Only that note's voice: with 16 Levels or a poly S600 sound the pad has other notes
    // sounding (held pads, the sequence), and one of those moved would never meet its release.
    if (ev->glide_ms > 0 && ev->pad >= 0)
        for (int i = 0; i < ENGINE_VOICES; i++) {
            struct voice *v = &e->voice[i];
            if (v->stage == V_FREE || v->stage == V_RELEASE || v->fading || v->pad != ev->pad || v->layer != layer) continue;
            if (v->key != ev->from_key) continue;
            v->glide += (float)(v->key - ev->key);
            v->glide_ms = ev->glide_ms;
            v->key = ev->key;
            if (!layer && ev->pad < ENGINE_SLOTS) e->last_key[ev->pad] = (float)ev->key, e->has_last[ev->pad] = 1;
            return v;
        }
    // A looping one-shot pressed on a pad is a toggle: the next hit stops it. Played by the
    // sequencer it starts over instead, every pass. (An S600 note holds until released.)
    if (p->loop_on && !p->gate && !p->synth && !layer) {
        int stopped = 0;
        for (int i = 0; i < ENGINE_VOICES; i++) {
            struct voice *v = &e->voice[i];
            if (v->stage != V_FREE && v->pad == ev->pad && !v->fading && v->stage != V_RELEASE) {
                if (ev->restart) start_fade(v); // out quickly, under the new start
                else start_release(v);
                stopped = 1;
            }
        }
        if (stopped && !ev->restart) return 0;
    }
    // Mono Legato: a note while this pad's voice still sounds (not yet released) takes that
    // voice to the new pitch, gliding with Portamento, its envelopes and LFO carrying on.
    if (p->synth && p->mono && p->legato && ev->pad >= 0)
        for (int i = 0; i < ENGINE_VOICES; i++) {
            struct voice *v = &e->voice[i];
            if (v->stage == V_FREE || v->stage == V_RELEASE || v->fading || v->pad != ev->pad || v->layer != layer) continue;
            if (!layer) {
                v->glide = p->porta_ms > 0 ? v->glide + (float)(v->key - ev->key) : 0;
                if (ev->pad < ENGINE_SLOTS) e->last_key[ev->pad] = (float)ev->key, e->has_last[ev->pad] = 1;
            }
            elog(e, ELOG_LEGATO, ev->pad, ev->key, i, v->key);
            v->key = ev->key;
            return v;
        }
    for (int i = 0; i < ENGINE_VOICES && !layer; i++) {
        struct voice *v = &e->voice[i];
        if (v->stage == V_FREE) continue;
        if (p->mono && v->pad == ev->pad) elog(e, ELOG_MONO_CUT, v->pad, v->key, i, v->stage), start_fade(v);
        // Mute groups work within one program, so two tracks' kits do not cut each other.
        if (p->mute_group > 0 && v->pad != ev->pad && v->p.mute_group == p->mute_group &&
            ((v->pad >= 0 && ev->pad >= 0 && v->pad / ENGINE_PROGRAM_PADS == ev->pad / ENGINE_PROGRAM_PADS) ||
             (v->pad <= ENGINE_KIT_PAD && ev->pad <= ENGINE_KIT_PAD)))
            start_fade(v);
    }
    struct voice *v = 0;
    for (int i = 0; i < ENGINE_VOICES && !v; i++)
        if (e->voice[i].stage == V_FREE) v = &e->voice[i];
    if (!v) {
        v = &e->voice[0];
        for (int i = 1; i < ENGINE_VOICES; i++)
            if ((int32_t)(e->voice[i].age - v->age) < 0) v = &e->voice[i];
        elog(e, ELOG_STEAL, v->pad, v->key, (int)(v - e->voice), v->stage);
    }
    memset(v, 0, sizeof *v);
    v->pad = ev->pad;
    v->key = ev->key;
    v->layer = layer;
    v->track = ev->track;
    v->track_cut = ev->track_cut;
    v->track_pan = ev->track_pan;
    v->lfo_rand = 0x9e3779b9u * (e->age + 1);
    v->age = e->age++;
    if (p->synth && !layer && ev->pad >= 0 && ev->pad < ENGINE_SLOTS) { // portamento slides from the last note
        if (p->porta_ms > 0 && e->has_last[ev->pad]) v->glide = e->last_key[ev->pad] - (float)ev->key;
        e->last_key[ev->pad] = (float)ev->key;
        e->has_last[ev->pad] = 1;
    }
    v->s = ev->s;
    v->p = *p;
    float hit = (float)(ev->vel < 1 ? 1 : ev->vel > 127 ? 127 : ev->vel);
    // Vel Mod Sft St: the softest hit starts the full time later, the hardest at Zone Start.
    double later = (double)p->soft_start_ms * ev->s->rate / 1000.0 * (127.0f - hit) / 126.0f;
    if (p->reverse) {
        v->pos = (double)p->end - 1.0 - later;
        if (v->pos < p->start) v->pos = p->start;
    } else {
        v->pos = (double)p->start + later;
        if (v->pos > p->end - 1) v->pos = p->end - 1;
    }
    float sens = (float)p->vel_sens / 100.0f;
    v->vel_gain = 1.0f - sens + sens * (hit / 127.0f);
    v->fade = 1.0f;
    v->delay = offset > 0 ? offset : 0;
    // The clocked reader, for sounds (the metronome's click stays as it is). The fixed clock is
    // the engine's one clock: the note's first edge is that clock's next, wherever the note starts.
    if (ev->pad != ENGINE_CLICK_PAD) v->rd.mode = atomic_load_explicit(&e->reader, memory_order_relaxed);
    if (v->rd.mode == READER_FIXED) {
        double period = (double)ENGINE_RATE / atomic_load_explicit(&e->reader_clock, memory_order_relaxed), at = (double)(e->now + v->delay);
        v->rd.next = ceil(at / period) * period - at;
    }
    // Dcy Md End holds the level and starts the decay so that it finishes with the sample.
    int after_attack = (p->decay_ms > 0 && !p->gate && !p->decay_end) ? V_DECAY : V_HOLD;
    if (p->synth) after_attack = V_DECAY; // falls to the sustain level
    v->decay_coef = env_coef(p->decay_ms);
    // Vel Mod Attack: a hard hit shortens the attack, by all of it at 100.
    float attack = (float)p->attack_ms * (1.0f - (float)p->vel_attack / 100.0f * hit / 127.0f);
    if (attack >= 1.0f) {
        v->stage = V_ATTACK;
        v->attack_step = 1000.0f / (attack * ENGINE_RATE);
    } else {
        v->stage = after_attack;
        v->env = 1.0f;
    }
    if (p->flt_attack_ms <= 0) {
        v->fenv = 1.0f;
        v->fenv_falling = 1;
    }
    return v;
}

// A MULTI instrument's note: the zone its note and velocity fall in gives the sample, its trim
// and loop and tuning (from the zone's root note); key tracking moves pan, filter, level and
// envelope times with the note. 0 when no zone answers: the note is silent.
static void keymap_params(const struct keymap *km, const struct km_zone *z, int note, struct pad_params *p);

static int keymap_note(const struct engine *e, const struct event *ev, struct event *out) {
    const struct keymap *km = &e->km[e->km_of[ev->pad] - 1];
    int note = 60 + ev->key, vel = ev->vel < 1 ? 1 : ev->vel > 127 ? 127 : ev->vel;
    const struct km_zone *z = 0;
    for (int i = 0; i < km->n && !z; i++)
        if (km->z[i].s && note >= km->z[i].lo && note <= km->z[i].hi && vel >= km->z[i].vlo && vel <= km->z[i].vhi) z = &km->z[i];
    if (!z) return 0;
    *out = *ev;
    out->s = z->s;
    out->s2 = 0;
    keymap_params(km, z, note, &out->p);
    return 1;
}

// The pad's settings made a zone's, for a note: its region, tuning, pan and level, and the key
// tracking.
static void keymap_params(const struct keymap *km, const struct km_zone *z, int note, struct pad_params *p) {
    p->layers = 1;
    p->start = z->start, p->end = z->end, p->loop = z->loop, p->loop_on = z->loop_on;
    p->semi += 60 - z->root + z->semi;
    p->fine += z->fine;
    double from = note - 60, oct = from / 12.0;
    int pan = p->pan + z->pan + (int)lround(km->kt_pan * from / 24.0);
    p->pan = pan < -50 ? -50 : pan > 50 ? 50 : pan;
    // The cutoff's scale is 20 Hz to 20 kHz over 0..100: an octave is 100 / log2(1000) of it.
    p->cutoff += (int)lround(km->kt_filter / 100.0 * from * 100.0 / (12.0 * 9.9658));
    double db = km->kt_level / 100.0 * 6.0 * oct; // the level is volume squared: a quarter of the dB in volume
    double vol = p->volume * (z->level / 100.0) * pow(10.0, db / 40.0);
    p->volume = (int32_t)lround(vol < 0 ? 0 : vol > 200 ? 200 : vol);
    if (km->kt_env) {
        double f = pow(2.0, -oct * km->kt_env / 100.0);
        p->decay_ms = (int32_t)lround(p->decay_ms * f), p->release_ms = (int32_t)lround(p->release_ms * f);
        p->flt_decay_ms = (int32_t)lround(p->flt_decay_ms * f), p->flt_release_ms = (int32_t)lround(p->flt_release_ms * f);
    }
}

// A pad, and the pad set as its Also Play, together. Only one step, so two pads that name
// each other cannot set each other off forever.
static void note_on(struct engine *e, const struct event *ev, int offset) {
    struct event multi;
    if (ev->track > 0 && ev->track < ENGINE_TRACKS) e->trk_cut[ev->track] = ev->track_cut, e->trk_pan[ev->track] = ev->track_pan;
    if (ev->pad >= ENGINE_S600 && ev->pad < ENGINE_SLOTS && e->km_of[ev->pad] && ev->p.synth) {
        if (!keymap_note(e, ev, &multi)) return;
        ev = &multi;
    }
    struct voice *first = start_voice(e, ev, offset, 0);
    int lt = atomic_load_explicit(&e->light_track, memory_order_relaxed);
    // The pads' lights: a pad played by hand, and the sequencer's notes on the track shown, not another's playing the same program.
    int shown = !ev->restart || !lt || !ev->track || ev->track == lt;
    if (first && shown && ev->pad >= 0 && ev->pad < ENGINE_SLOTS) atomic_fetch_add_explicit(&e->started[ev->pad], 1, memory_order_relaxed);
    elog(e, ev->restart ? ELOG_SEQ_ON : ELOG_LIVE_ON, ev->pad, ev->key, first ? (int)(first - e->voice) : -1, offset);
    if (first && ev->p.synth && ev->p.layers == 2 && ev->s2) { // the S600's second layer
        struct event two = *ev;
        two.s = ev->s2;
        layer2_params(&ev->p, &two.p);
        struct voice *second = start_voice(e, &two, offset, 1);
        if (second) second->glide = first->glide;
    }
    if (ev->pad < 0 || ev->p.also_pad <= 0 || ev->p.also_pad > ENGINE_PROGRAM_PADS) return;
    int also = ev->pad - ev->pad % ENGINE_PROGRAM_PADS + ev->p.also_pad - 1; // in the same program
    if (also == ev->pad || !e->pad[also].s) return;
    struct event other = {.type = EV_ON, .pad = also, .vel = ev->vel, .s = e->pad[also].s, .p = e->pad[also].p,
                          .track = ev->track, .track_cut = ev->track_cut, .track_pan = ev->track_pan};
    struct voice *v = start_voice(e, &other, offset, 0);
    if (v && shown) atomic_fetch_add_explicit(&e->started[also], 1, memory_order_relaxed);
    // It ends with the note that started it: an S600 sound holds until released, and nothing
    // else would release the other pad's voice.
    if (v) v->also_of = ev->pad + 1, v->also_key = ev->key;
}

static void apply_mix(struct engine *e, int track, int cut, int pan) {
    if (track <= 0 || track >= ENGINE_TRACKS) return;
    e->trk_cut[track] = cut, e->trk_pan[track] = pan;
    for (int i = 0; i < ENGINE_VOICES; i++) {
        struct voice *v = &e->voice[i];
        if (v->stage != V_FREE && v->track == track) v->track_cut = cut, v->track_pan = pan;
    }
}

void engine_track_mix_now(struct engine *e, int track, int level, int pan) {
    apply_mix(e, track, level_cut(level), pan);
}

static void process_events(struct engine *e) {
    unsigned tail = atomic_load_explicit(&e->tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&e->head, memory_order_acquire);
    while (tail != head) {
        const struct event *ev = &e->ring[tail % ENGINE_RING];
        switch (ev->type) {
        case EV_ON:
            note_on(e, ev, 0);
            break;
        case EV_SET_PAD:
            if (ev->pad >= 0 && ev->pad < ENGINE_SLOTS) {
                e->pad[ev->pad].s = ev->s;
                e->pad[ev->pad].s2 = ev->s2;
                e->pad[ev->pad].p = ev->p;
                if (!ev->s) e->km_of[ev->pad] = 0; // an emptied pad plays no key map either
            }
            break;
        case EV_KEYMAP:
            if (ev->pad >= 0 && ev->pad < ENGINE_SLOTS) {
                if (ev->km && ev->key >= 0 && ev->key < ENGINE_KEYMAPS) {
                    e->km[ev->key] = *ev->km;
                    e->km_of[ev->pad] = (unsigned char)(ev->key + 1);
                } else {
                    e->km_of[ev->pad] = 0;
                }
            }
            if (ev->km) atomic_store_explicit(&e->km_ack, ev->seq, memory_order_release);
            break;
        case EV_OFF: {
            int hit = 0;
            for (int i = 0; i < ENGINE_VOICES; i++) {
                struct voice *v = &e->voice[i];
                int mine = v->pad == ev->pad && (ev->key == ENGINE_KEY_ANY || ev->key == v->key);
                int also = v->also_of == ev->pad + 1 && (ev->key == ENGINE_KEY_ANY || ev->key == v->also_key);
                if (v->stage != V_FREE && v->p.gate && (mine || also)) hit += v->stage != V_RELEASE, start_release(v);
            }
            elog(e, ELOG_LIVE_OFF, ev->pad, ev->key, hit, 0);
            break;
        }
        case EV_UPDATE:
            for (int i = 0; i < ENGINE_VOICES; i++) {
                struct voice *v = &e->voice[i];
                if (v->stage != V_FREE && v->pad == ev->pad) {
                    if (v->layer) {
                        layer2_params(&ev->p, &v->p);
                    } else if (ev->pad >= ENGINE_S600 && ev->pad < ENGINE_SLOTS && e->km_of[ev->pad] && ev->p.synth) {
                        // A MULTI note: the new settings as its zone has them (its own region, root
                        // and key tracking), not the pad's bare ones. Its zone gone: left as it is.
                        const struct keymap *km = &e->km[e->km_of[ev->pad] - 1];
                        int note = 60 + v->key;
                        for (int z = 0; z < km->n; z++)
                            if (km->z[z].s == v->s && note >= km->z[z].lo && note <= km->z[z].hi) {
                                v->p = ev->p;
                                keymap_params(km, &km->z[z], note, &v->p);
                                break;
                            }
                    } else {
                        v->p = ev->p;
                    }
                }
            }
            if (ev->pad >= 0 && ev->pad < ENGINE_SLOTS) e->pad[ev->pad].p = ev->p;
            break;
        case EV_INSERTS:
            for (int i = 0; i < ENGINE_INSERTS; i++) {
                int was = e->ins_track[i];
                e->ins_track[i] = (ev->ins[i] > 0 && ev->ins[i] < ENGINE_TRACKS) || (ev->ins[i] >= ENGINE_INS_PAD && ev->ins[i] < ENGINE_INS_PAD + ENGINE_PADS) ? ev->ins[i] : 0;
                if (e->ins_track[i] != was) memset(e->ins_buf[i], 0, sizeof e->ins_buf[i]);
            }
            break;
        case EV_MIX:
            apply_mix(e, ev->track, ev->track_cut, ev->track_pan);
            break;
        case EV_SEND:
            if (ev->track > 0 && ev->track < ENGINE_TRACKS)
                for (int i = 0; i < ENGINE_SENDS; i++) e->send[ev->track][i] = ev->eq[i / 5][i % 5];
            break;
        case EV_EQ: { // a track's EQ: its bus, kept or taken; off frees it
            int at = -1, free_bus = -1;
            for (int b = 0; b < ENGINE_BUSES; b++) {
                if (e->bus[b].track == ev->track) at = b;
                if (!e->bus[b].track && free_bus < 0) free_bus = b;
            }
            if (!ev->track_cut) {
                if (at >= 0) e->bus[at].track = 0;
            } else {
                if (at < 0 && free_bus >= 0) { // a fresh bus starts from silence
                    at = free_bus;
                    memset(e->bus[at].z, 0, sizeof e->bus[at].z);
                    e->bus[at].track = ev->track;
                }
                if (at >= 0) memcpy(e->bus[at].c, ev->eq, sizeof e->bus[at].c);
            }
            break;
        }
        case EV_KILL_ALL:
            for (int i = 0; i < ENGINE_VOICES; i++) start_fade(&e->voice[i]);
            break;
        case EV_RETIRE:
            for (int i = 0; i < ENGINE_VOICES; i++)
                if (e->voice[i].s == ev->s) e->voice[i].stage = V_FREE;
            for (int i = 0; i < ENGINE_SLOTS; i++) {
                if (e->pad[i].s == ev->s) e->pad[i].s = 0;
                if (e->pad[i].s2 == ev->s) e->pad[i].s2 = 0;
            }
            for (int k = 0; k < ENGINE_KEYMAPS; k++) // a key map's zone playing it falls silent
                for (int i = 0; i < e->km[k].n; i++)
                    if (e->km[k].z[i].s == ev->s) e->km[k].z[i].s = 0;
            atomic_store_explicit(&e->retire_ack, ev->seq, memory_order_release);
            break;
        }
        tail++;
    }
    atomic_store_explicit(&e->tail, tail, memory_order_release);
}

void engine_play_pad(struct engine *e, int pad, int vel, int offset) {
    engine_play_pad_key(e, pad, vel, 0, offset);
}

void engine_play_pad_key(struct engine *e, int pad, int vel, int key, int offset) {
    engine_play_pad_mix(e, pad, vel, key, offset, 0, 100, 0);
}

void engine_play_pad_mix(struct engine *e, int pad, int vel, int key, int offset, int track, int level, int pan) {
    if (pad < 0 || pad >= ENGINE_SLOTS || !e->pad[pad].s) return;
    struct event ev = {.type = EV_ON, .pad = pad, .vel = vel, .key = key, .s = e->pad[pad].s, .s2 = e->pad[pad].s2,
                       .p = e->pad[pad].p, .track = track, .track_cut = level_cut(level), .track_pan = pan, .restart = 1};
    note_on(e, &ev, offset);
}

void engine_play_pad_glide(struct engine *e, int pad, int vel, int key, int offset, int track, int level, int pan, int glide_ms, int from_key) {
    if (pad < 0 || pad >= ENGINE_SLOTS || !e->pad[pad].s) return;
    struct event ev = {.type = EV_ON, .pad = pad, .vel = vel, .key = key, .s = e->pad[pad].s, .s2 = e->pad[pad].s2,
                       .p = e->pad[pad].p, .track = track, .track_cut = level_cut(level), .track_pan = pan, .restart = 1,
                       .glide_ms = glide_ms, .from_key = from_key};
    note_on(e, &ev, offset);
}

void engine_apply_param(struct engine *e, int pad, int param, int value) {
    if (pad < 0 || pad >= ENGINE_SLOTS) return;
    // Same order and ranges as the Vol, Filter and Tune pages: volume, pan, cutoff, reson, semi, fine.
    static const struct {
        size_t off;
        int min, max;
    } map[] = {
        {offsetof(struct pad_params, volume), 0, 100},  {offsetof(struct pad_params, pan), -50, 50},
        {offsetof(struct pad_params, cutoff), 0, 100},  {offsetof(struct pad_params, reso), 0, 100},
        {offsetof(struct pad_params, semi), -36, 36},   {offsetof(struct pad_params, fine), -100, 100},
    };
    if (param < 0 || param >= (int)(sizeof map / sizeof map[0])) return;
    int32_t v = map[param].min + (int32_t)((int64_t)(map[param].max - map[param].min) * value / 127);
    *(int32_t *)(void *)((char *)&e->pad[pad].p + map[param].off) = v;
    for (int i = 0; i < ENGINE_VOICES; i++) {
        struct voice *vo = &e->voice[i];
        // A second layer keeps its own level and tuning.
        if (vo->layer && (param == 0 || param == 4 || param == 5)) continue;
        if (vo->stage != V_FREE && vo->pad == pad) *(int32_t *)(void *)((char *)&vo->p + map[param].off) = v;
    }
}

void engine_release_pad(struct engine *e, int pad) {
    engine_release_pad_key(e, pad, ENGINE_KEY_ANY);
}

void engine_release_pad_key(struct engine *e, int pad, int key) {
    int hit = 0;
    for (int i = 0; i < ENGINE_VOICES; i++) {
        struct voice *v = &e->voice[i];
        if (v->stage != V_FREE && v->pad == pad && v->p.gate && (key == ENGINE_KEY_ANY || key == v->key))
            hit += v->stage != V_RELEASE, start_release(v);
    }
    elog(e, ELOG_SEQ_OFF, pad, key, hit, 0);
}

void engine_click(struct engine *e, int accent, int offset, int volume) {
    const struct sample *s = e->click[accent ? 1 : 0];
    struct event ev = {.type = EV_ON, .pad = ENGINE_CLICK_PAD, .vel = 127, .s = s};
    ev.p.end = s->frames;
    ev.p.volume = volume;
    ev.p.cutoff = 100;
    ev.p.mono = 1;
    // The clocked readers' notes come out half a step late: the click with them.
    if (atomic_load_explicit(&e->reader, memory_order_relaxed) != READER_NATIVE) offset += READER_DELAY;
    note_on(e, &ev, offset);
}

// S600 LPF: the Minimoog Model D's transistor ladder, after Huovilainen's model as simplified by
// Välimäki and Huovilainen (2006). Four one-pole stages, each with a zero at -0.3 (which keeps
// the cutoff where it should be at the top), the last stage fed back four times over through
// a tanh, as the ladder's differential pairs saturate: loud input thickens and squashes, and
// resonance at the top rings on by itself. Half the input is fed into the feedback (bass
// compensation 0.5), so the low end stays fat as resonance comes up, as on the Model D.
// Run at twice the rate, which keeps the resonant peak in tune at high cutoffs.
struct ladder_k {
    float g, res; // the stage coefficient and the feedback, both for the doubled rate
};

static inline float soft_tanh(float x) { // within 0.2% of tanh, much cheaper
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

static struct ladder_k ladder_coefs(float fc, float reso) {
    float wc = 2.0f * PI * fc / (2.0f * ENGINE_RATE);
    if (wc > 1.6f) wc = 1.6f;
    struct ladder_k k;
    k.g = 0.9892f * wc - 0.4342f * wc * wc + 0.1381f * wc * wc * wc - 0.0202f * wc * wc * wc * wc;
    // Resonance at 100 is a little past the edge, so the last stretch of the knob sings on its own.
    float r = 1.05f * reso * (1.0029f + 0.0526f * wc - 0.926f * wc * wc + 0.0218f * wc * wc * wc);
    k.res = 4.0f * r;
    return k;
}

static inline float ladder(float *y, float *xs, float in, struct ladder_k k) {
    float out = 0;
    for (int os = 0; os < 2; os++) {
        float d = 1.4f * in; // the input pushed into the ladder; the loop's own gain stays k.res
        float u = soft_tanh(d - k.res * (y[3] - 0.5f * d));
        float x = u;
        for (int st = 0; st < 4; st++) {
            float yn = k.g * (x + 0.3f * xs[st]) / 1.3f + (1.0f - k.g) * y[st];
            xs[st] = x;
            y[st] = yn;
            x = yn;
        }
        out = y[3];
    }
    return out * (1.0f + 0.5f * k.res / 4.0f) / 1.4f; // the level the input came in at
}

// The guards: a sample this big (or NaN) is a filter or effect gone wrong, never music. It is
// silenced and what held it starts again, so one bad moment cannot linger in a filter, an EQ or
// the master compressor. Each time is counted, for the log.
#define GUARD_MAX 64.0f // 36 dB over full scale
static atomic_uint guard_trips;

unsigned engine_guard_trips(void) {
    return atomic_load_explicit(&guard_trips, memory_order_relaxed);
}

// Keeps a buffer finite and within +-GUARD_MAX. 1 when it had to.
static int guard(float *buf, int n) {
    int bad = 0;
    for (int i = 0; i < n; i++)
        if (!(fabsf(buf[i]) < GUARD_MAX)) bad = 1;
    if (bad) {
        memset(buf, 0, (size_t)n * sizeof *buf);
        atomic_fetch_add_explicit(&guard_trips, 1u, memory_order_relaxed);
    }
    return bad;
}

// Zavalishin's trapezoidal state-variable filter, one section, one channel.
static inline float svf(struct filter_state *f, int ch, float in, float g, float k, int mode) {
    float h = 1.0f / (1.0f + g * (g + k));
    float hp = h * (in - (g + k) * f->s1[ch] - f->s2[ch]);
    float bp = g * hp + f->s1[ch];
    float lp = g * bp + f->s2[ch];
    f->s1[ch] = g * hp + bp;
    f->s2[ch] = g * bp + lp;
    return mode == 0 ? lp : mode == 1 ? hp : bp;
}

static void advance_filter_env(struct voice *v, int frames) {
    const struct pad_params *p = &v->p;
    float dt_ms = (float)frames * 1000.0f / ENGINE_RATE;
    if (p->synth) { // Env2: attack, decay to the sustain level, release once the note is let go
        float sus = (float)p->flt_sustain / 100.0f;
        if (v->stage == V_RELEASE) {
            int r = p->flt_release_ms > 1 ? p->flt_release_ms : 1;
            v->fenv *= (float)pow(SILENT, dt_ms / (float)r);
        } else if (!v->fenv_falling) {
            v->fenv += dt_ms / (float)(p->flt_attack_ms > 0 ? p->flt_attack_ms : 1);
            if (v->fenv >= 1.0f) {
                v->fenv = 1.0f;
                v->fenv_falling = 1;
            }
        } else {
            int d = p->flt_decay_ms > 1 ? p->flt_decay_ms : 1;
            v->fenv = sus + (v->fenv - sus) * (float)pow(SILENT, dt_ms / (float)d);
        }
        return;
    }
    if (!v->fenv_falling) {
        v->fenv += dt_ms / (float)(p->flt_attack_ms > 0 ? p->flt_attack_ms : 1);
        if (v->fenv >= 1.0f) {
            v->fenv = 1.0f;
            v->fenv_falling = 1;
        }
    } else if (p->flt_decay_ms > 0) {
        v->fenv *= (float)pow(SILENT, dt_ms / (float)p->flt_decay_ms);
    }
}

// A glide (portamento or a slide) this block: the semitones still to go, shrinking to 0.
static float glide_step(struct voice *v, int frames) {
    if (v->glide == 0.0f) return 0;
    int ms = v->glide_ms > 0 ? v->glide_ms : v->p.porta_ms > 1 ? v->p.porta_ms : 1;
    v->glide *= (float)pow(0.01, (double)frames * 1000.0 / ((double)ms * ENGINE_RATE));
    if (fabsf(v->glide) < 0.001f) v->glide = 0, v->glide_ms = 0;
    return v->glide;
}

// An S600 voice's pitch offset this block: portamento, the bend wheel and the LFO (whose
// mod wheel depth adds to its own). Also the LFO's filter (octaves) and level change.
static double synth_pitch(struct voice *v, int bend, int mod, int frames, float *octaves, float *gain) {
    const struct pad_params *p = &v->p;
    double semis = 0;
    semis += glide_step(v, frames);
    float b = (float)bend / 8192.0f;
    semis += b > 0 ? b * (float)p->bend_up : b * (float)p->bend_down;
    float hz = 0.05f * powf(400.0f, (float)p->lfo_rate / 100.0f);
    v->lfo_phase += (double)hz * frames / ENGINE_RATE;
    if (v->lfo_phase >= 1.0) {
        v->lfo_phase -= floor(v->lfo_phase);
        v->lfo_rand = v->lfo_rand * 1664525u + 1013904223u;
        v->lfo_held = (float)(v->lfo_rand >> 8) / (float)(1u << 24) * 2.0f - 1.0f;
    }
    float ph = (float)v->lfo_phase, w;
    switch (p->lfo_shape) {
    case LFO_SINE: w = sinf(2.0f * PI * ph); break;
    case LFO_SQUARE: w = ph < 0.5f ? 1.0f : -1.0f; break;
    case LFO_SAW_UP: w = 2.0f * ph - 1.0f; break;
    case LFO_SAW_DOWN: w = 1.0f - 2.0f * ph; break;
    case LFO_RANDOM: w = v->lfo_held; break;
    default: w = ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph; break;
    }
    v->lfo_ms += (float)frames * 1000.0f / ENGINE_RATE;
    if (p->lfo_delay_ms > 0 && v->lfo_ms < (float)p->lfo_delay_ms) w *= v->lfo_ms / (float)p->lfo_delay_ms;
    float wheel = (float)mod / 127.0f;
    float depth = (float)p->lfo_pitch + (float)p->mod_pitch * wheel;
    semis += w * depth / 100.0f * 2.0f; // 100 swings two semitones each way
    float fdepth = (float)p->lfo_filter + (p->mod_flt_open ? 0.0f : (float)p->mod_filter * wheel);
    *octaves = w * fdepth / 100.0f * 2.0f;
    if (p->mod_flt_open) *octaves += (float)p->mod_filter / 100.0f * wheel * 3.0f; // OPEN: up to three octaves
    float adepth = (float)p->lfo_amp + (float)p->mod_level * wheel;
    if (adepth > 100.0f) adepth = 100.0f;
    *gain = 1.0f - adepth / 100.0f * 0.5f * (1.0f - w);
    return semis;
}

// Pitch, NATIVE and a machine's STEPPED: the step through the sound in 4.12 fixed point (a 4096th
// of a sample), as the MPC60's L4003 chip counts it, and each output the stored sample at or
// before the position, held, never blended with the next. Gritty: pitched up it aliases, pitched
// down it steps. (MAME's L4003 reads this way. The chip itself weighs six samples: a machine's
// SMOOTH, reader.h. Sampling's own Pitch, before a sound is stored, is high quality: recorder.c.)
#define PITCH_STEPS 4096

// The machine's input filter as rows of weights for one pair of rates (engine.h): made when a
// pair is first met (129 rows of up to ENGINE_BANK_TAPS weights, on the thread rendering: a few
// tenths of a millisecond on a computer, not measured on the device), kept for the
// ENGINE_BANKS pairs last met.
static const struct machine_bank *bank_for(struct engine *e, int rate, struct machine_kernel kn) {
    struct machine_bank *banks = e->mach.banks, *b = 0, *old = &banks[0];
    for (int i = 0; i < ENGINE_BANKS; i++) {
        if (banks[i].rate == rate && banks[i].clock_hz == e->mach.m.clock_hz && banks[i].tab == kn.tab && banks[i].emph == e->mach.m.emph) b = &banks[i];
        if (banks[i].used < old->used) old = &banks[i];
    }
    if (b) {
        b->used = ++e->mach.bank_clock, b->block = e->now + 1;
        return b;
    }
    double per = (double)rate / e->mach.m.clock_hz, scale = per > 1 ? 1 / per : 1;
    int back = (int)ceil(kn.post / scale + (e->mach.m.emph ? (MACHINE_PRE_TAPS - 1) * per : 0)), ahead = (int)ceil(kn.pre / scale); // frames before the instant, and after it
    int taps = back + ahead;
    if (taps > ENGINE_BANK_TAPS) return 0; // a sound far above the machine's rate: the plain way
    if (old->block == e->now + 1) return 0; // every one is in use in this block: the plain way, not a bank made over and over
    b = old;
    b->rate = rate, b->clock_hz = e->mach.m.clock_hz, b->tab = kn.tab, b->emph = e->mach.m.emph, b->taps = taps, b->before = back - 1;
    b->used = ++e->mach.bank_clock, b->block = e->now + 1;
    for (int p = 0; p <= ENGINE_BANK_PHASES; p++) {
        double f = (double)p / ENGINE_BANK_PHASES, sum = 0;
        for (int i = 0; i < taps; i++) // the frame floor(t) - before + i: f + before - i frames before the instant
            sum += b->w[p][i] = (float)machine_weight_for(&e->mach.m, &kn, f + b->before - i, scale, per);
        // Every row adds up to one: a steady level comes out the same wherever between two frames
        // the instant falls (else the level would waver at the difference of the two rates).
        for (int i = 0; i < taps && sum > 0.5; i++) b->w[p][i] = (float)(b->w[p][i] / sum);
    }
    return b;
}

// The weights for a sound at `rate` on the machine as it is, or NULL when there is nothing to
// filter (or they cannot be had): once for a block of a voice.
static const struct machine_bank *machine_bank_of(struct engine *e, int rate) {
    const struct machine *m = &e->mach.m;
    struct machine_kernel kn = machine_kernel_for(m, rate);
    return kn.tab ? bank_for(e, rate, kn) : 0;
}

// Sample k of the sound as the machine holds it (reader.h's machine_fetch, the fast way where it can be).
static void machine_sample(const struct machine *m, const struct machine_bank *b, const struct sample *s, long k, float *l, float *r) {
    int ch = s->channels;
    double t = (double)k * s->rate / m->clock_hz;
    long first = (long)floor(t) - (b ? b->before : 0);
    if (!b) { // nothing to filter, or no weights to be had
        machine_fetch(m, s->data, s->frames, ch, s->rate, k, l, r);
        return;
    }
    float ph = (float)(t - floor(t)) * ENGINE_BANK_PHASES;
    int p = (int)ph;
    if (p >= ENGINE_BANK_PHASES) p = ENGINE_BANK_PHASES - 1;
    float g = ph - (float)p;
    float fl = 0, fr = 0;
    // At the sound's ends the frames that are not there count as silence (as machine_fetch has
    // it): the part of the row that is over the sound.
    long from = first < 0 ? -first : 0, to = first + b->taps > s->frames ? s->frames - first : b->taps;
    if (to > from) machine_dot(s->data + (first + from) * ch, ch, b->w[p] + from, b->w[p + 1] + from, g, (int)(to - from), &fl, &fr);
    *l = machine_word(m, fl, k, 0, s->frames);
    *r = ch == 2 ? machine_word(m, fr, k, 1, s->frames) : *l;
}

static void machine_now(struct engine *e);

void engine_test_machine_sample(struct engine *e, const struct sample *s, long k, float *l, float *r) {
    machine_now(e);
    machine_sample(&e->mach.m, machine_bank_of(e, s->rate), s, k, l, r);
}

// The FIXED machine for the block about to be rendered: what it is now, and its output filter's
// two sections (four poles, Butterworth, 3 dB down at 0.45 of its clock).
static void machine_now(struct engine *e) {
    struct machine m = {atomic_load_explicit(&e->reader_clock, memory_order_relaxed), atomic_load_explicit(&e->reader_bits, memory_order_relaxed),
                        atomic_load_explicit(&e->machine_in, memory_order_relaxed), atomic_load_explicit(&e->machine_compand, memory_order_relaxed), 0, 0, 0};
    m.interp = atomic_load_explicit(&e->machine_interp, memory_order_relaxed);
    m.emph = atomic_load_explicit(&e->machine_emph, memory_order_relaxed);
    int noise_db = atomic_load_explicit(&e->machine_noise, memory_order_relaxed);
    m.noise = noise_db ? powf(10.0f, (float)-noise_db / 20.0f) : 0;
    if (memcmp(&m, &e->mach.m, sizeof m) != 0) e->mach.gen++; // another machine: samples a note remembers are not its
    e->mach.m = m;
    double fc = 0.45 * e->mach.m.clock_hz;
    e->mach.out = atomic_load_explicit(&e->machine_out, memory_order_relaxed) && fc < 0.45 * ENGINE_RATE;
    // The outputs' noise: there whatever plays, at the level set whether the filter is in or not
    // (the filter takes the top of it off, so what is left is raised to the level).
    int hiss_db = atomic_load_explicit(&e->machine_hiss, memory_order_relaxed);
    int fixed = atomic_load_explicit(&e->reader, memory_order_relaxed) == READER_FIXED;
    e->mach.hiss = fixed && hiss_db ? powf(10.0f, (float)-hiss_db / 20.0f) * (e->mach.out ? (float)sqrt(0.5 * ENGINE_RATE / (1.03 * fc)) : 1) : 0;
    double k = tan(PI * fc / ENGINE_RATE);
    for (int s = 0; e->mach.out && s < 2; s++) {
        double q = 1 / (2 * cos(PI * (2 * s + 1) / 8)), norm = 1 / (1 + k / q + k * k);
        e->mach.c[s][0] = (float)(k * k * norm), e->mach.c[s][1] = 2 * e->mach.c[s][0], e->mach.c[s][2] = e->mach.c[s][0];
        e->mach.c[s][3] = (float)(2 * (k * k - 1) * norm), e->mach.c[s][4] = (float)((1 - k / q + k * k) * norm);
    }
}

// The noise of the machine's outputs, on the mix: what its DAC, output filters and amplifiers
// add after the sound has left memory. It is the same whatever plays and however hard, and it
// is there when nothing does; each side has its own. It is made ahead of the output filter, so
// with the filter in it is the duller hiss of a filtered output.
static void machine_hiss(struct engine *e, float *out, int frames) {
    if (e->mach.hiss <= 0) return;
    unsigned x = e->mach.hiss_rng ? e->mach.hiss_rng : 0x9e3779b9u;
    float g = e->mach.hiss * 1.7320508f / 2147483648.0f * 0.5f; // four numbers added: near enough Gaussian, of this level
    for (int n = 0; n < frames * 2; n++) {
        float v = 0;
        for (int i = 0; i < 4; i++) {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            v += (float)(int)x;
        }
        v *= g;
        for (int s = 0; e->mach.out && s < 2; s++) {
            const float *c = e->mach.c[s];
            float *z = e->mach.hiss_z[n & 1][s], y = c[0] * v + z[0];
            z[0] = c[1] * v - c[3] * y + z[1];
            z[1] = c[2] * v - c[4] * y;
            v = y;
        }
        out[n] += v;
    }
    e->mach.hiss_rng = x;
}

// The voice's position kept inside its sound: past the end (or, reversed, before the start) a
// loop takes it round. 0 when the sound is over.
static inline int voice_in_sound(struct voice *v, int32_t start, int32_t end, double loop) {
    const struct pad_params *p = &v->p;
    if (!p->reverse) {
        if (v->pos >= end) {
            if (!p->loop_on) return 0;
            v->pos = loop + fmod(v->pos - end, end - loop);
        }
    } else {
        double low = p->loop_on ? loop : start;
        if (v->pos < low) {
            if (!p->loop_on) return 0;
            v->pos = (end - 1) - fmod(low - v->pos, end - low);
            if (v->pos < low) v->pos = low;
        }
    }
    return 1;
}

// A short list of slots (as many as there are voices at most): is one in it, and putting one in.
static inline int slot_in(const int *list, int n, int slot) {
    for (int i = 0; i < n; i++)
        if (list[i] == slot) return 1;
    return 0;
}

static inline int slot_mark(int *list, int n, int slot) {
    if (slot < 0 || slot >= ENGINE_SLOTS || slot_in(list, n, slot) || n >= ENGINE_VOICES) return n;
    list[n] = slot;
    return n + 1;
}

static void render_voice(struct engine *e, struct voice *v, float *out, int frames, int e_bend, int e_mod) {
    const struct sample *s = v->s;
    const struct pad_params *p = &v->p;
    int32_t end = p->end < s->frames ? p->end : s->frames;
    int32_t start = p->start < 0 ? 0 : p->start;
    if (end <= start) {
        v->stage = V_FREE;
        return;
    }
    int32_t loop = p->loop < start ? start : p->loop >= end ? end - 1 : p->loop;
    double semis = (double)p->semi + p->fine / 100.0 + v->key;
    float lfo_octaves = 0, lfo_gain = 1;
    if (p->synth) semis += synth_pitch(v, e_bend, e_mod, frames, &lfo_octaves, &lfo_gain);
    else semis += glide_step(v, frames); // a slide on a drum pad's sound
    double step = (double)s->rate / ENGINE_RATE * pow(2.0, semis / 12.0);
    double exact = step;
    step = floor(step * PITCH_STEPS + 0.5) / PITCH_STEPS; // the chip's 4.12 pitch steps
    if (step < 1.0 / PITCH_STEPS) step = 1.0 / PITCH_STEPS;
    // The clocked reader: its clock's period in output samples, and how far through the sound
    // each edge goes. VARIABLE: one stored sample an edge, the clock following the pitch (past
    // READER_MAX_EDGES in an output sample, more than one). FIXED: the 4.12 step, at its clock.
    struct reader *rd = &v->rd;
    const struct machine_bank *mbank = 0;
    double rloop = loop, rd_period = 1, rd_inc = 1, mper = 1; // mper: the sound's frames to one of the machine's samples
    long mloop = 0; // FIXED, a loop going forward: its length in the machine's samples
    if (rd->mode == READER_VARIABLE) {
        rd_inc = step > READER_MAX_EDGES ? ceil(step / READER_MAX_EDGES) : 1;
        rd_period = rd_inc / step;
    } else if (rd->mode == READER_FIXED) {
        // The machine as it is now (a note sounding follows its clock). The 4.12 step is through
        // what the machine holds, the sound at its clock's rate: at the sound's own pitch exactly
        // one of its samples a tick.
        rd_period = (double)ENGINE_RATE / e->mach.m.clock_hz;
        mper = (double)s->rate / e->mach.m.clock_hz;
        rd_inc = floor(exact * rd_period / mper * PITCH_STEPS + 0.5) / PITCH_STEPS;
        if (rd_inc < 1.0 / PITCH_STEPS) rd_inc = 1.0 / PITCH_STEPS;
        rd_inc *= mper; // the position stays in the sound's own frames
        mbank = machine_bank_of(e, s->rate);
        // A loop is a whole number of the machine's samples, as it must be on the machine: every pass the same.
        double turns = floor((end - loop) / mper + 0.5);
        rloop = end - (turns < 1 ? 1 : turns) * mper;
        if (rloop < start) rloop = loop;
        else if (p->loop_on && !p->reverse) mloop = turns < 1 ? 1 : (long)turns;
    }
    float vol = (float)p->volume / 100.0f;
    float mix = (100.0f - (float)v->track_cut) / 100.0f; // the track mixer's level, on the same curve
    vol = vol * vol * v->vel_gain * lfo_gain * mix * mix;
    int pan = p->pan + v->track_pan;
    pan = pan < -50 ? -50 : pan > 50 ? 50 : pan;
    float theta = ((float)pan + 50.0f) / 100.0f * (PI / 2.0f);
    float gl = (float)cos(theta) * SQRT2, gr = (float)sin(theta) * SQRT2;

    int sections = 0, mode = 0, moog = 0;
    float g = 0, k = 2, k_first = 2, drive = 1;
    struct ladder_k lk = {0, 0};
    // LPF is on by default. Fully open with no envelope it changes nothing, so skip it.
    int open_lpf = p->filter == FILTER_LP2 && p->cutoff >= 100 && p->flt_depth <= 0 && (!p->synth || (!p->lfo_filter && !p->mod_filter));
    if (p->filter != FILTER_OFF && !open_lpf) {
        advance_filter_env(v, frames);
        sections = (p->filter == FILTER_LP4 || p->filter == FILTER_HP4 || p->filter == FILTER_BP4) ? 2 : 1;
        mode = (p->filter == FILTER_HP2 || p->filter == FILTER_HP4) ? 1
             : (p->filter == FILTER_BP2 || p->filter == FILTER_BP4) ? 2 : 0;
        float octaves = (float)p->flt_depth / 100.0f * v->fenv * 6.0f + lfo_octaves;
        float fc = 20.0f * (float)pow(1000.0, (double)p->cutoff / 100.0) * (float)pow(2.0, octaves);
        float top = 0.45f * ENGINE_RATE;
        fc = fc < 20.0f ? 20.0f : fc > top ? top : fc;
        g = (float)tan(PI * fc / ENGINE_RATE);
        k = 2.0f - 1.95f * ((float)p->reso / 100.0f);
        // LPF: a 2-pole low-pass like the MPC3000's, whose resonance stays musical and
        // never whistles. Its exact curve still needs measuring against a real MPC3000.
        if (p->filter == FILTER_LP2) k = 2.0f - 1.6f * ((float)p->reso / 100.0f);
        k_first = k;
        if (p->filter == FILTER_MOOG) { // S600 LPF: the ladder, in place of the sections
            moog = 1;
            sections = 0;
            lk = ladder_coefs(fc, (float)p->reso / 100.0f);
        }
    }

    int ch = s->channels;
    int first = v->delay < frames ? v->delay : frames;
    v->delay -= first;
    for (int n = first; n < frames; n++) {
        float l, r;
        if (rd->mode == READER_NATIVE) {
            if (!voice_in_sound(v, start, end, rloop)) {
                v->stage = V_FREE;
                return;
            }
            int32_t i0 = (int32_t)v->pos;
            if (i0 < 0) i0 = 0;
            if (i0 >= s->frames) i0 = s->frames - 1;
            l = s->data[i0 * ch]; // the sample at or before the position, held (the MPC60)
            r = ch == 2 ? s->data[i0 * 2 + 1] : l;
        } else {
            if (rd->ended) { // the last step's tail, then the voice is free
                if (--rd->ended == 0) {
                    v->stage = V_FREE;
                    return;
                }
            } else {
                while (rd->next <= 0) { // the clock's edges up to this output sample
                    if (!voice_in_sound(v, start, end, rloop)) { // over: the DAC goes to nothing
                        reader_edge(rd, -rd->next, 0, 0, ch == 2);
                        rd->ended = READER_TAPS;
                        break;
                    }
                    if (rd->mode == READER_FIXED) { // the machine's sample there (4.12 steps are well over the 1e-4)
                        float ml, mr;
                        double mq = v->pos / mper; // the position in the machine's samples
                        long mk = (long)(mq + 1e-4);
                        if (!e->mach.m.interp) {
                            if (rd->memo_k != mk + 1 || rd->memo_gen != e->mach.gen) { // pitched down the same one is asked for again and again
                                machine_sample(&e->mach.m, mbank, s, mk, &rd->memo[0], &rd->memo[1]);
                                rd->memo_k = mk + 1, rd->memo_gen = e->mach.gen;
                            }
                            ml = rd->memo[0], mr = rd->memo[1];
                        } else {
                            // Six of the machine's samples about the position, two before it to three
                            // after, weighed by how far past the first of the middle pair it is. Those
                            // already worked out are kept: a step on is one new sample.
                            double at = mq - (double)mk; // (at its own pitch: none, to the last bit)
                            int ph = at <= 1e-6 ? 0 : (int)(at * MACHINE_INTERP_PHASES);
                            if (ph >= MACHINE_INTERP_PHASES) ph = MACHINE_INTERP_PHASES - 1;
                            long base = mk - 2, lastk = (long)((end - 1) / mper), d = base - (rd->win_k - 3);
                            int from = 0, to = MACHINE_INTERP_TAPS; // the ones to work out
                            if (rd->win_k && rd->memo_gen == e->mach.gen && d > -MACHINE_INTERP_TAPS && d < MACHINE_INTERP_TAPS) {
                                if (d > 0) memmove(rd->win[0], rd->win[d], (size_t)(MACHINE_INTERP_TAPS - d) * sizeof rd->win[0]), from = MACHINE_INTERP_TAPS - (int)d;
                                else if (d < 0) memmove(rd->win[-d], rd->win[0], (size_t)(MACHINE_INTERP_TAPS + d) * sizeof rd->win[0]), to = (int)-d;
                                else to = 0;
                            }
                            for (int j = from; j < to; j++) { // (before the start and past the end: the first and the last, held)
                                long k = base + j;
                                while (mloop && (double)k * mper >= end) k -= mloop; // past a loop's end: its start again
                                k = k < 0 ? 0 : k > lastk ? (lastk < 0 ? 0 : lastk) : k;
                                machine_sample(&e->mach.m, mbank, s, k, &rd->win[j][0], &rd->win[j][1]);
                            }
                            rd->win_k = base + 3, rd->memo_gen = e->mach.gen, rd->memo_k = 0;
                            const float *w = machine_interp_w[ph];
                            ml = mr = 0;
                            for (int j = 0; j < MACHINE_INTERP_TAPS; j++) ml += w[j] * rd->win[j][0], mr += w[j] * rd->win[j][1];
                        }
                        if (e->mach.m.emph) { // the cut, on each sample the voice's clock puts out
                            for (int x = 0; x <= (ch == 2); x++) {
                                float in = x ? mr : ml, st = in + (float)MACHINE_DE_A * rd->de[x];
                                float y = (float)(MACHINE_DE_B0 / MACHINE_DE_DC) * st + (float)(MACHINE_DE_B1 / MACHINE_DE_DC) * rd->de[x];
                                rd->de[x] = st;
                                if (x) mr = y;
                                else ml = y;
                            }
                        }
                        reader_edge(rd, -rd->next, ml, mr, ch == 2);
                    } else {
                        int32_t i0 = (int32_t)v->pos;
                        if (i0 < 0) i0 = 0;
                        if (i0 >= s->frames) i0 = s->frames - 1;
                        reader_edge(rd, -rd->next, s->data[i0 * ch], ch == 2 ? s->data[i0 * 2 + 1] : 0, ch == 2);
                    }
                    v->pos += p->reverse ? -rd_inc : rd_inc;
                    rd->next += rd_period;
                }
                rd->next -= 1;
            }
            reader_out(rd, &l, &r, ch == 2);
            if (rd->mode == READER_FIXED && e->mach.out) { // the machine's filter after its DAC
                for (int k = 0; k < 2; k++) {
                    const float *c = e->mach.c[k];
                    for (int x = 0; x <= (ch == 2); x++) {
                        float *z = v->recon[k][x], in = x ? r : l, y = c[0] * in + z[0];
                        z[0] = c[1] * in - c[3] * y + z[1];
                        z[1] = c[2] * in - c[4] * y;
                        if (x) r = y;
                        else l = y;
                    }
                }
                if (ch != 2) r = l;
            }
        }

        for (int c = 0; c < sections; c++) {
            float kc = c + 1 < sections ? k_first : k;
            l = svf(&v->f[c], 0, c ? l : l * drive, g, kc, mode);
            r = svf(&v->f[c], 1, c ? r : r * drive, g, kc, mode);
        }
        if (moog) {
            l = ladder(v->lad_y[0], v->lad_x[0], l, lk);
            r = ch == 2 ? ladder(v->lad_y[1], v->lad_x[1], r, lk) : l;
        }
        if (!(fabsf(l) < GUARD_MAX) || !(fabsf(r) < GUARD_MAX)) { // blown up (or NaN): its filter starts again
            memset(v->f, 0, sizeof v->f);
            memset(v->lad_y, 0, sizeof v->lad_y), memset(v->lad_x, 0, sizeof v->lad_x);
            l = r = 0;
            atomic_fetch_add_explicit(&guard_trips, 1u, memory_order_relaxed);
        }

        switch (v->stage) {
        case V_ATTACK:
            v->env += v->attack_step;
            if (v->env >= 1.0f) {
                v->env = 1.0f;
                v->stage = p->synth || (p->decay_ms > 0 && !p->gate && !p->decay_end) ? V_DECAY : V_HOLD;
            }
            break;
        case V_HOLD:
            if (p->decay_end && p->decay_ms > 0 && !p->gate && !p->loop_on && !p->synth) {
                double left = p->reverse ? v->pos - start : end - v->pos; // sample frames to go
                if (left / step * 1000.0 / ENGINE_RATE <= p->decay_ms) v->stage = V_DECAY;
            }
            break;
        case V_DECAY:
            if (p->synth) { // Env1 falls to the sustain level and holds there
                float sus = (float)p->sustain / 100.0f;
                v->env = sus + (v->env - sus) * v->decay_coef;
                if (sus > 0 && v->env - sus < 0.0005f) {
                    v->env = sus;
                    v->stage = V_HOLD;
                    if (!p->gate) start_release(v); // one-shot: no holding, straight on to the release
                }
            } else {
                v->env *= v->decay_coef;
            }
            break;
        case V_RELEASE:
            v->env *= v->release_coef;
            break;
        default:
            break;
        }
        if ((v->stage == V_DECAY || v->stage == V_RELEASE) && v->env < SILENT) {
            v->stage = V_FREE;
            return;
        }
        float amp = v->env * vol;
        if (v->fading) {
            v->fade -= 1.0f / FADE_FRAMES;
            if (v->fade <= 0.0f) {
                v->stage = V_FREE;
                return;
            }
            amp *= v->fade;
        }
        out[n * 2] += l * amp * gl;
        out[n * 2 + 1] += r * amp * gr;
        if (rd->mode == READER_NATIVE) v->pos += p->reverse ? -step : step;
    }
}

// One band of a bus: a biquad, transposed direct form II, both channels.
static void biquad(float *x, int frames, const float c[5], float z[2][2]) {
    for (int ch = 0; ch < 2; ch++) {
        float z1 = z[ch][0], z2 = z[ch][1];
        for (int i = 0; i < frames; i++) {
            float in = x[i * 2 + ch], y = c[0] * in + z1;
            z1 = c[1] * in - c[3] * y + z2;
            z2 = c[2] * in - c[4] * y;
            x[i * 2 + ch] = y;
        }
        z[ch][0] = z1, z[ch][1] = z2;
    }
}

// A block onto its USB individual output, at gain g: mono summed (centre is unity), or stereo as it is.
static void to_outs(struct engine *e, int a, const float *buf, int frames, float g) {
    if (a >= 1 && a <= ENGINE_OUTS) {
        float *o = e->outs[a - 1];
        for (int n = 0; n < frames; n++) o[n] += (buf[n * 2] + buf[n * 2 + 1]) * 0.5f * g;
    } else if (a >= ENGINE_OUTS + 1 && a < ENGINE_OUT_CODES) {
        float *l = e->outs[a - ENGINE_OUTS - 1], *r = e->outs[a - ENGINE_OUTS];
        for (int n = 0; n < frames; n++) l[n] += buf[n * 2] * g, r[n] += buf[n * 2 + 1] * g;
    }
}

// A track's level on its output (Indiv Out Volume), on the voices' squared curve.
static float trk_gain(const struct engine *e, int t) {
    float v = t > 0 && t < ENGINE_TRACKS ? (float)atomic_load_explicit(&e->trk_ovol[t], memory_order_relaxed) / 100.0f : 1.0f;
    return v * v;
}

// What a voice sends to each bus: its track's sends (`track_on`), and its pad's own to buses A-C
// (`pad_on`) on top, no more than all of it. Whether it sends anything.
static int voice_sends(const struct engine *e, const struct voice *v, int track_on, int pad_on, float s[ENGINE_SENDS]) {
    int any = 0;
    const float *t = track_on && v->track > 0 && v->track < ENGINE_TRACKS ? e->send[v->track] : 0;
    for (int k = 0; k < ENGINE_SENDS; k++) {
        float g = t ? t[k] : 0;
        if (pad_on && k < 3 && v->p.send[k] > 0) g += (float)v->p.send[k] / 100.0f;
        s[k] = g > 1 ? 1 : g;
        any |= s[k] > 0;
    }
    return any;
}

void engine_render(struct engine *e, float *out, int frames) {
    if (frames > ENGINE_MAX_BLOCK) { // longer than a bus holds: in pieces
        for (int done = 0; done < frames; done += ENGINE_MAX_BLOCK)
            engine_render(e, out + done * 2, frames - done < ENGINE_MAX_BLOCK ? frames - done : ENGINE_MAX_BLOCK);
        return;
    }
    memset(out, 0, (size_t)frames * 2 * sizeof(float));
    struct timespec t_start;
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    process_events(e);
    machine_now(e);
    for (int b = 0; b < ENGINE_BUSES; b++)
        if (e->bus[b].track) memset(e->bus[b].buf, 0, (size_t)frames * 2 * sizeof(float));
    for (int b = 0; b < ENGINE_INSERTS; b++)
        if (e->ins_track[b]) memset(e->ins_buf[b], 0, (size_t)frames * 2 * sizeof(float));
    if (e->hook) e->hook(e->hook_ctx, e, frames);
    int lit[ENGINE_VOICES], nlit = 0; // the slots with a voice in this block (a voice has one slot)
    int bend = atomic_load_explicit(&e->bend, memory_order_relaxed);
    int mod = atomic_load_explicit(&e->mod, memory_order_relaxed);
    int active = 0;
    int sends_on = atomic_load_explicit(&e->sends_on, memory_order_relaxed) && e->fx_hook;
    int pad_sends = sends_on && atomic_load_explicit(&e->pad_sends, memory_order_relaxed);
    int fx_pad = e->fx_hook ? atomic_load_explicit(&e->fx_pad, memory_order_relaxed) : -1;
    if (sends_on || fx_pad >= 0)
        for (int b = 0; b <= ENGINE_SENDS; b++) memset(e->fxbus[b], 0, (size_t)frames * 2 * sizeof(float));
    // USB individual outputs: by pad, a voice there goes to its output as it is rendered (its track's
    // fader and pan on it, its track's inserts skipped); by track, a track's sound after its inserts,
    // EQ, fader and pan. With outs_keep off it leaves the main mix (and its sends) for the output.
    int outs = atomic_load_explicit(&e->outs_on, memory_order_relaxed);
    int by_track = outs && atomic_load_explicit(&e->outs_by_track, memory_order_relaxed);
    int keep = !outs || atomic_load_explicit(&e->outs_keep, memory_order_relaxed);
    if (outs)
        for (int c = 0; c < ENGINE_OUTS; c++) memset(e->outs[c], 0, (size_t)frames * sizeof(float));
    // The pad on Input Effects' PAD chain, going to an output: it goes through the chain like any
    // other time, and its output takes the chain's return (after the effects' hook, below).
    int pad_out = 0;
    float pad_out_g = 1;
    for (int i = 0; i < ENGINE_VOICES; i++) {
        struct voice *v = &e->voice[i];
        if (v->stage == V_FREE) continue;
        float *to = out; // a track with its EQ on mixes into its bus
        for (int b = 0; b < ENGINE_BUSES && v->track > 0; b++)
            if (e->bus[b].track == v->track) to = e->bus[b].buf;
        int ins = -1; // a track with inserts: into its own bus at full level and centre (fader, pan, sends after)
        for (int b = 0; b < ENGINE_INSERTS && e->insert_hook; b++) {
            int k = e->ins_track[b], slot = k - ENGINE_INS_PAD;
            if (k >= ENGINE_INS_PAD ? v->pad >= 0 && (v->pad == slot || v->pad == slot + ENGINE_S600) : k && k == v->track) ins = b;
        }
        int ins_by_pad = ins >= 0 && e->ins_track[ins] >= ENGINE_INS_PAD; // its fader, pan and sends as any voice's, then the inserts
        int trk_a = by_track && v->track > 0 && v->track < ENGINE_TRACKS ? atomic_load_explicit(&e->trk_out[v->track], memory_order_relaxed) : 0;
        int by_pad = outs && !by_track && v->pad >= 0 && v->p.usb_out > 0 && v->p.usb_out < ENGINE_OUT_CODES;
        int out_a = by_pad ? v->p.usb_out : by_track && to == out && ins < 0 ? trk_a : 0; // by track: here only when no bus comes after
        if (out_a && fx_pad >= 0 && (v->pad == fx_pad || v->pad == fx_pad + ENGINE_S600)) {
            pad_out = out_a; // through the PAD chain below, as without the outputs
            if (!by_pad) pad_out_g = trk_gain(e, v->track);
            else if (v->p.usb_follow_off && v->p.volume > 0) { // its own output level against its stereo Volume
                float sv = (float)v->p.volume / 100.0f, iv = (float)(100 - v->p.usb_vol_cut) / 100.0f;
                pad_out_g = (iv * iv) / (sv * sv);
            }
            out_a = 0;
        }
        if (out_a && ins_by_pad) ins = -1, ins_by_pad = 0; // to an output: no per-pad inserts on the way
        int ins_pad = out_a && ins >= 0; // by pad on a track with inserts: the mix through them, the output as before
        if (out_a) { // rendered alone: to its output, and to where it would have gone
            float one[ENGINE_MAX_BLOCK * 2];
            memset(one, 0, (size_t)frames * 2 * sizeof(float));
            // A pad with its own output level (Follow ster vol: NO): rendered at full Volume, then each
            // side at its own, on the voices' squared curve. Stereo Volume 0 takes it out of the mix.
            float g_mix = 1, g_out = 1;
            int cut = v->track_cut, pan = v->track_pan;
            if (ins_pad) v->track_cut = 0, v->track_pan = 0; // the insert bus wants it at full level and centre
            if (by_pad && v->p.usb_follow_off) {
                int32_t vol = v->p.volume;
                float sv = (float)vol / 100.0f, iv = (float)(100 - v->p.usb_vol_cut) / 100.0f;
                g_mix = sv * sv, g_out = iv * iv;
                v->p.volume = 100;
                render_voice(e, v, one, frames, bend, mod);
                v->p.volume = vol;
            } else {
                render_voice(e, v, one, frames, bend, mod);
            }
            v->track_cut = cut, v->track_pan = pan;
            if (!by_pad) g_out = trk_gain(e, v->track); // by track: the track's own level there
            if (ins_pad) { // the output as before (the track's fader and pan on it, no inserts); the mix into the inserts
                float tm = (100.0f - (float)e->trk_cut[v->track]) / 100.0f, g = tm * tm;
                float theta = ((float)e->trk_pan[v->track] + 50.0f) / 100.0f * (PI / 2.0f);
                float gl = g * (float)cos(theta) * SQRT2, gr = g * (float)sin(theta) * SQRT2;
                if (gl > g) gl = g;
                if (gr > g) gr = g;
                float side[ENGINE_MAX_BLOCK * 2];
                for (int n = 0; n < frames; n++) side[n * 2] = one[n * 2] * gl, side[n * 2 + 1] = one[n * 2 + 1] * gr;
                to_outs(e, out_a, side, frames, g_out);
                for (int n = 0; n < frames * 2; n++) e->ins_buf[ins][n] += one[n] * g_mix; // fader, pan and sends after
                float ps[ENGINE_SENDS]; // the pad's own sends: from before the inserts, at the track's fader and pan
                if (voice_sends(e, v, 0, pad_sends && keep, ps))
                    for (int k = 0; k < ENGINE_SENDS; k++)
                        if (ps[k] > 0)
                            for (int n = 0; n < frames * 2; n++) e->fxbus[k][n] += side[n] * g_mix * ps[k];
                if (v->stage != V_FREE) {
                    active++;
                    nlit = slot_mark(lit, nlit, v->pad);
                }
                continue;
            }
            to_outs(e, out_a, one, frames, g_out);
            if (by_pad || keep) { // a pad is in the mix at its stereo Volume; a track, kept or not
                for (int n = 0; n < frames * 2; n++) one[n] *= g_mix;
                for (int n = 0; n < frames * 2; n++) to[n] += one[n];
                float send[ENGINE_SENDS];
                int sending = voice_sends(e, v, sends_on, pad_sends, send);
                for (int k = 0; sending && k < ENGINE_SENDS; k++)
                    if (send[k] > 0)
                        for (int n = 0; n < frames * 2; n++) e->fxbus[k][n] += one[n] * send[k];
            }
            if (v->stage != V_FREE) {
                active++;
                nlit = slot_mark(lit, nlit, v->pad);
            }
            continue;
        }
        if (ins_by_pad) { // per pad: rendered as any voice (fader, pan, sends from it), into the pad's insert bus
            float one[ENGINE_MAX_BLOCK * 2];
            memset(one, 0, (size_t)frames * 2 * sizeof(float));
            render_voice(e, v, one, frames, bend, mod);
            float send[ENGINE_SENDS];
            int sending = voice_sends(e, v, sends_on, pad_sends, send);
            for (int k = 0; sending && k < ENGINE_SENDS; k++)
                if (send[k] > 0)
                    for (int n = 0; n < frames * 2; n++) e->fxbus[k][n] += one[n] * send[k];
            for (int n = 0; n < frames * 2; n++) e->ins_buf[ins][n] += one[n];
            if (v->stage != V_FREE) {
                active++;
                nlit = slot_mark(lit, nlit, v->pad);
            }
            continue;
        }
        if (ins >= 0 && !(fx_pad >= 0 && (v->pad == fx_pad || v->pad == fx_pad + ENGINE_S600))) {
            int cut = v->track_cut, pan = v->track_pan;
            float ps[ENGINE_SENDS];
            int ta = by_track && v->track > 0 && v->track < ENGINE_TRACKS ? atomic_load_explicit(&e->trk_out[v->track], memory_order_relaxed) : 0;
            v->track_cut = 0, v->track_pan = 0;
            if (voice_sends(e, v, 0, pad_sends && (!ta || keep), ps)) {
                // The pad's own sends: from before the inserts, at the track's fader and pan (as the bus has them after).
                float one[ENGINE_MAX_BLOCK * 2];
                memset(one, 0, (size_t)frames * 2 * sizeof(float));
                render_voice(e, v, one, frames, bend, mod);
                for (int n = 0; n < frames * 2; n++) e->ins_buf[ins][n] += one[n];
                float tm = (100.0f - (float)e->trk_cut[v->track]) / 100.0f, g = tm * tm;
                float theta = ((float)e->trk_pan[v->track] + 50.0f) / 100.0f * (PI / 2.0f);
                float gl = g * (float)cos(theta) * SQRT2, gr = g * (float)sin(theta) * SQRT2;
                if (gl > g) gl = g;
                if (gr > g) gr = g;
                for (int k = 0; k < ENGINE_SENDS; k++)
                    if (ps[k] > 0)
                        for (int n = 0; n < frames; n++)
                            e->fxbus[k][n * 2] += one[n * 2] * gl * ps[k], e->fxbus[k][n * 2 + 1] += one[n * 2 + 1] * gr * ps[k];
            } else {
                render_voice(e, v, e->ins_buf[ins], frames, bend, mod);
            }
            v->track_cut = cut, v->track_pan = pan;
            if (v->stage != V_FREE) {
                active++;
                nlit = slot_mark(lit, nlit, v->pad);
            }
            continue;
        }
        int on_pad = fx_pad >= 0 && (v->pad == fx_pad || v->pad == fx_pad + ENGINE_S600);
        // A track going to an output, out of the mix: its sends go with it (none left behind)
        float send[ENGINE_SENDS];
        int sending = voice_sends(e, v, sends_on && !(trk_a && !keep), pad_sends && !(trk_a && !keep), send);
        if (!on_pad && !sending) {
            render_voice(e, v, to, frames, bend, mod);
        } else { // rendered alone, then to the pad bus, or to its place and its sends
            float one[ENGINE_MAX_BLOCK * 2];
            memset(one, 0, (size_t)frames * 2 * sizeof(float));
            render_voice(e, v, one, frames, bend, mod);
            float *dest = on_pad ? e->fxbus[ENGINE_SENDS] : to;
            for (int n = 0; n < frames * 2; n++) dest[n] += one[n];
            for (int k = 0; sending && !on_pad && k < ENGINE_SENDS; k++)
                if (send[k] > 0)
                    for (int n = 0; n < frames * 2; n++) e->fxbus[k][n] += one[n] * send[k];
        }
        if (v->stage != V_FREE) {
            active++;
            nlit = slot_mark(lit, nlit, v->pad);
        }
    }
    for (int b = 0; b < ENGINE_INSERTS && e->insert_hook; b++) { // each track with inserts: its effects, fader, pan, sends
        int t = e->ins_track[b];
        if (!t) continue;
        float *buf = e->ins_buf[b];
        e->insert_hook(e->insert_ctx, e, t, buf, frames);
        if (t >= ENGINE_INS_PAD) { // a pad's: its fader, pan and sends were on its notes already
            if (guard(buf, frames * 2)) memset(buf, 0, (size_t)frames * 2 * sizeof(float));
            for (int n = 0; n < frames * 2; n++) out[n] += buf[n];
            continue;
        }
        float mix = (100.0f - (float)e->trk_cut[t]) / 100.0f, g = mix * mix; // the fader, on the voices' curve
        float theta = ((float)e->trk_pan[t] + 50.0f) / 100.0f * (PI / 2.0f);
        float gl = g * (float)cos(theta) * SQRT2, gr = g * (float)sin(theta) * SQRT2;
        if (gl > g) gl = g; // pan only ever lowers a side: centre is unity, as on the voices' own pan
        if (gr > g) gr = g;
        for (int n = 0; n < frames; n++) buf[n * 2] *= gl, buf[n * 2 + 1] *= gr;
        if (guard(buf, frames * 2)) memset(buf, 0, (size_t)frames * 2 * sizeof(float));
        int ta = by_track && t < ENGINE_TRACKS ? atomic_load_explicit(&e->trk_out[t], memory_order_relaxed) : 0;
        for (int k = 0; sends_on && (!ta || keep) && k < ENGINE_SENDS; k++)
            if (e->send[t][k] > 0)
                for (int n = 0; n < frames * 2; n++) e->fxbus[k][n] += buf[n] * e->send[t][k];
        float *to = out;
        for (int q = 0; q < ENGINE_BUSES; q++)
            if (e->bus[q].track == t) to = e->bus[q].buf;
        if (ta && to == out) { // no EQ after: to its output here
            to_outs(e, ta, buf, frames, trk_gain(e, t));
            if (!keep) continue;
        }
        for (int n = 0; n < frames * 2; n++) to[n] += buf[n];
    }
    for (int b = 0; b < ENGINE_BUSES; b++) { // each EQ'd track through its three bands, into the outputs
        if (!e->bus[b].track) continue;
        for (int k = 0; k < 3; k++) biquad(e->bus[b].buf, frames, e->bus[b].c[k], e->bus[b].z[k]);
        if (guard(e->bus[b].buf, frames * 2)) memset(e->bus[b].z, 0, sizeof e->bus[b].z);
        int ta = by_track && e->bus[b].track < ENGINE_TRACKS ? atomic_load_explicit(&e->trk_out[e->bus[b].track], memory_order_relaxed) : 0;
        if (ta) to_outs(e, ta, e->bus[b].buf, frames, trk_gain(e, e->bus[b].track)); // the track after its EQ
        if (ta && !keep) continue;
        for (int i = 0; i < frames * 2; i++) out[i] += e->bus[b].buf[i];
    }
    if (sends_on || fx_pad >= 0) e->fx_hook(e->fx_ctx, e, out, frames); // the effects' returns
    if (pad_out && fx_pad >= 0) { // the PAD chain's pad on its output, after the chain (the bus is its return)
        to_outs(e, pad_out, e->fxbus[ENGINE_SENDS], frames, pad_out_g);
        if (by_track && !keep)
            for (int n = 0; n < frames * 2; n++) out[n] -= e->fxbus[ENGINE_SENDS][n]; // out of the mix, as its track is
    }
    machine_hiss(e, out, frames);
    guard(out, frames * 2); // nothing out of range reaches the input, master or outputs
    struct timespec t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_end);
    float took = (float)((t_end.tv_sec - t_start.tv_sec) + (t_end.tv_nsec - t_start.tv_nsec) * 1e-9) / ((float)frames / ENGINE_RATE);
    e->now += frames;
    float was = atomic_load_explicit(&e->load, memory_order_relaxed);
    atomic_store_explicit(&e->load, took > was ? took : was * 0.995f + took * 0.005f, memory_order_relaxed);
    // Which slots sound, for the pad lights: only those of the last block and of this one are
    // written (not all ENGINE_SLOTS of them, every block).
    for (int i = 0; i < e->nlit; i++)
        if (!slot_in(lit, nlit, e->lit[i])) atomic_store_explicit(&e->playing[e->lit[i]], 0, memory_order_relaxed);
    for (int i = 0; i < nlit; i++) atomic_store_explicit(&e->playing[lit[i]], 1, memory_order_relaxed);
    memcpy(e->lit, lit, sizeof lit), e->nlit = nlit;
    { // each pad's newest note (its first layer): where it is, for the screens' playhead
        int slot[ENGINE_VOICES], n = 0;
        int32_t at[ENGINE_VOICES];
        uint32_t newest[ENGINE_VOICES];
        for (int i = 0; i < ENGINE_VOICES; i++) {
            const struct voice *v = &e->voice[i];
            if (v->stage == V_FREE || v->fading || v->layer || v->pad < 0 || v->pad >= ENGINE_SLOTS) continue;
            int k = 0;
            while (k < n && slot[k] != v->pad) k++;
            if (k < n && (int32_t)(v->age - newest[k]) < 0) continue;
            if (k == n) slot[n++] = v->pad;
            newest[k] = v->age, at[k] = (int32_t)v->pos;
        }
        for (int i = 0; i < e->nheads; i++)
            if (!slot_in(slot, n, e->heads[i])) atomic_store_explicit(&e->play_pos[e->heads[i]], -1, memory_order_relaxed);
        for (int i = 0; i < n; i++) atomic_store_explicit(&e->play_pos[slot[i]], at[i], memory_order_relaxed);
        memcpy(e->heads, slot, sizeof slot), e->nheads = n;
    }
    atomic_store_explicit(&e->voices, active, memory_order_relaxed);
    float pl = atomic_load_explicit(&e->peak_l, memory_order_relaxed);
    float pr = atomic_load_explicit(&e->peak_r, memory_order_relaxed);
    for (int i = 0; i < frames; i++) {
        float l = fabsf(out[i * 2]), r = fabsf(out[i * 2 + 1]);
        if (l > pl) pl = l;
        if (r > pr) pr = r;
    }
    atomic_store_explicit(&e->peak_l, pl, memory_order_relaxed);
    atomic_store_explicit(&e->peak_r, pr, memory_order_relaxed);
    atomic_fetch_add_explicit(&e->clock, frames, memory_order_release);
}
