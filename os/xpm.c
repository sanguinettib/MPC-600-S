// A modern MPC's drum program (.xpm, MPC Software 2.x / 3.x, MPC Beats, Force): an XML file
// beside its WAVs, as an expansion or a project's [ProjectData] folder holds them.
//
//   <Program type="Drum">, <ProgramName>, then <Instruments>: <Instrument number="N"> is pad N
//   (1-128, A01 first; files from MPC Software 1.x count from 0). Each instrument has the pad's
//   settings, then <Layers>: up to four (eight in 3.x) <Layer>s, each a sample with its own
//   level, pan, tuning, velocity range and trim.
//
//   Levels go by the square, as ours do: an instrument's <Volume> 0.707946 is 0 dB (1.0 is +6 dB),
//   a layer's 1.0 is 0 dB. <Pan> 0..1, 0.5 the middle. <TuneCoarse> semitones, <TuneFine> cents.
//   <VolumeAttack>, <VolumeDecay> 0..1 (an MPC 2500 program brought in by MPC Software has its
//   0..100 over 100); <VolumeDecayType> True: decay timed to end with the sample (the MPC 2500's END).
//   <TriggerMode> 0 one-shot, else the note is held. <MuteGroup> 0 none.
//
//   A layer's <SliceIndex> says which part of its sample it plays: 128 the whole of it; 129 its own
//   trim, <SliceStart> to <SliceEnd> (the last frame it plays); 0-127 a slice the WAV itself marks. Expansions are made of
//   such "chain" WAVs, every hit of a kind end to end, with the slices in a "slic" chunk (a 16-bit
//   version, a 32-bit count, then 14 bytes a slice: start, end (exclusive), loop start, 16-bit
//   loop mode) and again in an "atem" chunk's JSON ("Slice 3": {"Start": .., "End": ..}). The
//   XPM's own SliceStart / SliceEnd for those are not kept up to date: the WAV's are used.
//
// Our drum pads play one sample, so a pad takes one layer (LOUDEST: the one the hardest hit plays,
// the first when layers cycle or play at random; or a layer by its number), or MIX: the layers the
// hardest hit plays summed into one sound, each at its own tuning, level and pan. A slice the WAV
// marks, if it is less than half of it, is cut out into a sound of its own, so a chain WAV is not
// kept whole in memory for one hit of it; a layer's own trim stays a trim of the whole sample, to
// be moved on the Trim page.
#include "os.h"
#include "snd.h"
#include "wav.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int clampi(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static int mpc_ms(int v) { // the MPC's 0..100 attack and decay, as milliseconds (as disk.c's)
    v = clampi(v, 0, 100);
    return v * v * 3 / 10;
}

// ---- A little XML: the text of <tag> between a and b ----

static const char *find_in(const char *a, const char *b, const char *needle) {
    size_t n = strlen(needle);
    for (const char *p = a; p && p + n <= b; p++) {
        p = memchr(p, needle[0], (size_t)(b - p));
        if (!p || p + n > b) return 0;
        if (memcmp(p, needle, n) == 0) return p;
    }
    return 0;
}

static void unescape(char *t) { // &amp; &lt; &gt; &quot; &apos;
    static const char *const ENT[5][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
    char *w = t;
    for (const char *r = t; *r;) {
        int done = 0;
        if (*r == '&')
            for (int i = 0; i < 5 && !done; i++) {
                size_t l = strlen(ENT[i][0]);
                if (strncmp(r, ENT[i][0], l) == 0) *w++ = ENT[i][1][0], r += l, done = 1;
            }
        if (!done) *w++ = *r++;
    }
    *w = 0;
}

static int tag_text(const char *a, const char *b, const char *tag, char *out, size_t n) {
    char open[64], empty[64];
    snprintf(open, sizeof open, "<%s>", tag);
    snprintf(empty, sizeof empty, "<%s/>", tag);
    out[0] = 0;
    const char *p = find_in(a, b, open);
    if (!p) return find_in(a, b, empty) != 0;
    p += strlen(open);
    const char *e = find_in(p, b, "</");
    if (!e) return 0;
    size_t l = (size_t)(e - p) < n - 1 ? (size_t)(e - p) : n - 1;
    memcpy(out, p, l);
    out[l] = 0;
    unescape(out);
    return 1;
}

static double tag_num(const char *a, const char *b, const char *tag, double def) {
    char t[64];
    return tag_text(a, b, tag, t, sizeof t) && t[0] ? atof(t) : def;
}

static int tag_bool(const char *a, const char *b, const char *tag, int def) {
    char t[16];
    if (!tag_text(a, b, tag, t, sizeof t) || !t[0]) return def;
    return !strcasecmp(t, "true") || atoi(t) != 0;
}

static int attr_num(const char *p) { // the number in number="N" just after p
    const char *q = strchr(p, '"');
    return q ? atoi(q + 1) : -1;
}

// ---- A chain WAV's slices ----

// The WAV's slices, from its "slic" chunk, else its "atem" JSON: how many (0 none); *out, start and
// end (exclusive) of each, in frames of the file. Freed by the caller.
static int wav_slices(const char *path, int32_t **out) {
    *out = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char h[12], c[8];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return fclose(f), 0;
    int n = 0;
    char *atem = 0;
    while (!n && fread(c, 1, 8, f) == 8) {
        uint32_t l = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
        long next = ftell(f) + (long)l + (l & 1);
        if (!memcmp(c, "slic", 4) && l >= 6 && l < (1u << 20)) {
            unsigned char *b = malloc(l);
            if (b && fread(b, 1, l, f) == l) {
                uint32_t cnt = b[2] | b[3] << 8 | b[4] << 16 | (uint32_t)b[5] << 24;
                if (cnt > 0 && cnt <= 4096 && 6 + cnt * 14 <= l && (*out = malloc(cnt * 2 * sizeof **out))) {
                    for (uint32_t i = 0; i < cnt; i++) {
                        const unsigned char *x = b + 6 + i * 14;
                        (*out)[i * 2] = (int32_t)(x[0] | x[1] << 8 | x[2] << 16 | (uint32_t)x[3] << 24);
                        (*out)[i * 2 + 1] = (int32_t)(x[4] | x[5] << 8 | x[6] << 16 | (uint32_t)x[7] << 24);
                    }
                    n = (int)cnt;
                }
            }
            free(b);
        } else if (!memcmp(c, "atem", 4) && !atem && l < (1u << 22)) {
            atem = malloc(l + 1);
            if (atem && fread(atem, 1, l, f) == l) atem[l] = 0;
            else free(atem), atem = 0;
        }
        if (fseek(f, next, SEEK_SET) != 0) break;
    }
    fclose(f);
    if (!n && atem) { // "Num slices": 8, then "Slice 0": { "Start": 0, "End": 68657, ...
        const char *p = strstr(atem, "\"Num slices\"");
        int cnt = p && (p = strchr(p, ':')) ? atoi(p + 1) : 0;
        if (cnt > 0 && cnt <= 4096 && (*out = malloc((size_t)cnt * 2 * sizeof **out))) {
            for (int i = 0; i < cnt; i++) {
                char key[32];
                snprintf(key, sizeof key, "\"Slice %d\"", i);
                const char *k = strstr(atem, key), *st = k ? strstr(k, "\"Start\"") : 0, *en = k ? strstr(k, "\"End\"") : 0;
                if (!st || !en || !(st = strchr(st, ':')) || !(en = strchr(en, ':'))) break;
                (*out)[i * 2] = (int32_t)atol(st + 1), (*out)[i * 2 + 1] = (int32_t)atol(en + 1);
                n = i + 1;
            }
        }
    }
    free(atem);
    if (!n) free(*out), *out = 0;
    return n;
}

// ---- The program ----

#define XPM_LAYERS 8 // MPC Software 3.x: eight a pad (2.x: four)
struct xpm_layer {
    int num, slice, vel_end, reverse, in_mix; // its number; SliceIndex (128 whole, 129 its own trim); in MIX's sum
    int32_t from, to, loop_at;                // its own trim (to 0: none) and loop start (-1 none)
    double vol, pan, cents;                   // its Volume (1.0 0 dB), Pan (0.5 the middle), tuning
    char sample[128], path[900];              // the sample's name; the WAV found, or ""
};

struct xpm_pad {
    int pad, nl, use;                         // our pad; its layers; the one taken (-1: some mixed into one)
    struct xpm_layer l[XPM_LAYERS];
    double vol, pan, cents;                   // the pad's own
    int attack_ms, decay_ms, decay_end, gate, mono, mute_group;
    float *mix;                               // MIX: the layers summed, stereo at ENGINE_RATE
    int32_t mix_frames;
    struct sample *sound; // one temporary reference until the kit is ready
    struct pad_params params;
    char name[40];
};

static void base_name(const char *in, char *out, size_t n) { // the file name, without folders or extension
    const char *s = in;
    for (const char *p = in; *p; p++)
        if (*p == '/' || *p == '\\') s = p + 1;
    snprintf(out, n, "%s", s);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = 0;
}

// A pad's settings, and its layers that play something (active, with a sample). 0: none.
static int read_pad(const char *a, const char *b, struct xpm_pad *x) {
    const char *la = find_in(a, b, "<Layers>"), *lb = la ? find_in(la, b, "</Layers>") : 0;
    if (!la || !lb) return 0;
    x->nl = 0;
    for (const char *p = la; x->nl < XPM_LAYERS && (p = find_in(p, lb, "<Layer number=\"")); p++) {
        const char *e = find_in(p, lb, "</Layer>");
        if (!e) break;
        struct xpm_layer *l = &x->l[x->nl];
        char nm[128] = "", file[300] = "";
        tag_text(p, e, "SampleName", nm, sizeof nm);
        tag_text(p, e, "SampleFile", file, sizeof file);
        if ((nm[0] || file[0]) && tag_bool(p, e, "Active", 1)) {
            l->num = attr_num(p);
            if (nm[0]) snprintf(l->sample, sizeof l->sample, "%s", nm);
            else base_name(file, l->sample, sizeof l->sample);
            l->vel_end = (int)tag_num(p, e, "VelEnd", 127);
            l->slice = (int)tag_num(p, e, "SliceIndex", 129);
            int32_t ss = (int32_t)tag_num(p, e, "SliceStart", 0), se = (int32_t)tag_num(p, e, "SliceEnd", 0);
            int32_t ms = (int32_t)tag_num(p, e, "SampleStart", 0), me = (int32_t)tag_num(p, e, "SampleEnd", 0);
            if (se > ss) l->from = ss, l->to = se + 1;      // SliceEnd: the last frame played
            else if (me > ms) l->from = ms, l->to = me + 1; // MPC Software 1.x
            else l->from = l->to = 0;
            l->loop_at = tag_num(p, e, "SliceLoop", 0) != 0 ? (int32_t)tag_num(p, e, "SliceLoopStart", ss) : -1;
            l->reverse = (int)tag_num(p, e, "Direction", 0) == 1;
            l->vol = tag_num(p, e, "Volume", 1.0), l->pan = tag_num(p, e, "Pan", 0.5);
            l->cents = 100.0 * (tag_num(p, e, "TuneCoarse", 0) + tag_num(p, e, "Pitch", 0)) + tag_num(p, e, "TuneFine", 0);
            x->nl++;
        }
        p = e;
    }
    if (!x->nl) return 0;
    x->vol = tag_num(a, la, "Volume", 0.707946), x->pan = tag_num(a, la, "Pan", 0.5);
    x->cents = 100.0 * tag_num(a, la, "TuneCoarse", 0) + tag_num(a, la, "TuneFine", 0);
    // The envelope and how the pad plays.
    x->gate = (int)tag_num(a, la, "TriggerMode", 0) != 0;
    x->attack_ms = clampi(mpc_ms((int)lround(tag_num(a, la, "VolumeAttack", 0) * 100)), 0, 2000);
    int ad = tag_bool(a, la, "VolumeADEnvelope", 1), dec = (int)lround(tag_num(a, la, "VolumeDecay", 0.05) * 100);
    x->decay_end = tag_bool(a, la, "VolumeDecayType", 1);
    if (x->gate) x->decay_ms = mpc_ms((int)lround(tag_num(a, la, "VolumeRelease", 0) * 100));
    else if (dec >= 99 || (!ad && tag_num(a, la, "VolumeSustain", 0) >= 0.99)) x->decay_ms = 0; // to the end
    else x->decay_ms = x->decay_end && dec <= 5 ? 0 : mpc_ms(dec);                            // END with the default: to the end
    x->mono = tag_bool(a, la, "Mono", 0);
    x->mute_group = clampi((int)tag_num(a, la, "MuteGroup", 0), 0, 32);
    return 1;
}

// Which layers the pad plays (XPM_LOUDEST, a layer's number, XPM_MIX): x->use the one taken, or -1
// with in_mix set on those summed. MIX sums the layers the hardest hit plays (velocity-switched
// softer ones are left out); a layer asked for that the pad does not have: the loudest.
static void choose(struct xpm_pad *x, int which) {
    int top = -1, loud = 0, inmix = 0;
    for (int k = 0; k < x->nl; k++)
        if (x->l[k].vel_end > top) top = x->l[k].vel_end, loud = k;
    x->use = loud;
    if (which == XPM_MIX) {
        for (int k = 0; k < x->nl; k++) inmix += x->l[k].in_mix = x->l[k].vel_end >= top;
        if (inmix > 1) x->use = -1;
    } else if (which > 0)
        for (int k = 0; k < x->nl; k++)
            if (x->l[k].num == which) x->use = k;
}

// The pad's name: the sample's, without a "Chain-" in front; a slice's number after it.
static void pad_name(const struct xpm_layer *x, char *out, size_t n) {
    const char *nm = x->sample;
    if (!strncasecmp(nm, "chain-", 6) || !strncasecmp(nm, "chain ", 6) || !strncasecmp(nm, "chain_", 6)) nm += 6;
    if (x->slice >= 0 && x->slice < 128) {
        char num[8];
        int l = snprintf(num, sizeof num, " %d", x->slice + 1);
        snprintf(out, n, "%.*s%s", 16 - l, nm, num);
    } else snprintf(out, n, "%.16s", nm);
}

// MIX: frames a..b of w added into the pad's sum, at the layer's tuning, level and pan (and backwards
// if it plays so), resampled to ENGINE_RATE. 0, or -1 out of memory.
static int mix_in(struct xpm_pad *x, const struct xpm_layer *l, const struct sample *w, int32_t a, int32_t b) {
    double step = pow(2.0, l->cents / 1200.0) * w->rate / ENGINE_RATE;
    if (step <= 0) return 0;
    int32_t len = (int32_t)((b - a - 1) / step) + 1;
    if (len > x->mix_frames) {
        float *m = realloc(x->mix, (size_t)len * 2 * sizeof *m);
        if (!m) return -1;
        memset(m + (size_t)x->mix_frames * 2, 0, (size_t)(len - x->mix_frames) * 2 * sizeof *m);
        x->mix = m, x->mix_frames = len;
    }
    double pan = l->pan * 2.0 - 1.0, th = ((pan < -1 ? -1 : pan > 1 ? 1 : pan) + 1.0) * M_PI / 4.0;
    float amp = (float)(l->vol * l->vol), gl = amp * (float)(cos(th) * M_SQRT2), gr = amp * (float)(sin(th) * M_SQRT2);
    int ch = w->channels, last = b - a - 1;
    for (int32_t i = 0; i < len; i++) {
        double pos = i * step;
        int32_t k = (int32_t)pos, k2 = k < last ? k + 1 : k;
        float t = (float)(pos - k);
        int32_t f1 = l->reverse ? b - 1 - k : a + k, f2 = l->reverse ? b - 1 - k2 : a + k2;
        const float *p1 = w->data + (size_t)f1 * ch, *p2 = w->data + (size_t)f2 * ch;
        float left = p1[0] + (p2[0] - p1[0]) * t, right = ch == 2 ? p1[1] + (p2[1] - p1[1]) * t : left;
        x->mix[i * 2] += left * gl, x->mix[i * 2 + 1] += right * gr;
    }
    return 0;
}

// Reads a drum program: its pads that play something, *n of them, each with its layers chosen; the
// caller frees them. NULL: *n is -1 not an XPM, -2 not a drum program. The WAVs are not looked for.
static struct xpm_pad *read_kit(const char *path, int which, char *pname, size_t pn, int *n) {
    *n = -1;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *xml = size > 0 && size < (64L << 20) ? malloc((size_t)size + 1) : 0;
    if (!xml || fread(xml, 1, (size_t)size, f) != (size_t)size) return fclose(f), free(xml), NULL;
    fclose(f);
    xml[size] = 0;
    const char *end = xml + size;
    const char *prog = find_in(xml, end, "<Program type=\"");
    if (!find_in(xml, end, "<MPCVObject>") || !prog) return free(xml), NULL;
    if (strncmp(prog + 15, "Drum\"", 5) != 0) return *n = -2, free(xml), NULL; // a keygroup, plugin, MIDI or audio program
    const char *ia = find_in(prog, end, "<Instruments>"), *ib = ia ? find_in(ia, end, "</Instruments>") : 0;
    if (!ia || !ib) return free(xml), NULL;

    if (!tag_text(prog, ia, "ProgramName", pname, pn) || !pname[0]) {
        base_name(path, pname, pn);
        size_t l = strlen(pname); // "Program01.Drum": MPC Software's project files say what kind they are
        if (l > 5 && !strcasecmp(pname + l - 5, ".drum")) pname[l - 5] = 0;
    }

    // Pad numbers count from 1, but from 0 in MPC Software 1.x's files.
    int base = find_in(ia, ib, "<Instrument number=\"0\">") ? 0 : 1, got = 0;
    struct xpm_pad *pads = calloc(OS_PADS, sizeof *pads);
    if (!pads) return free(xml), NULL;
    for (const char *p = ia; got < OS_PADS && (p = find_in(p, ib, "<Instrument number=\"")); p++) {
        const char *e = find_in(p, ib, "</Instrument>");
        if (!e) break;
        int pad = attr_num(p) - base;
        struct xpm_pad *x = &pads[got];
        if (pad >= 0 && pad < OS_PADS && read_pad(p, e, x)) {
            x->pad = pad, got++;
            choose(x, which);
        }
        p = e;
    }
    free(xml);
    *n = got;
    return pads;
}

static void folder_of(const char *path, char *dir, size_t n) {
    snprintf(dir, n, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    else snprintf(dir, n, ".");
}

static int wanted(const struct xpm_pad *x, int k) { // the pad plays layer k: its one, or one of those it mixes
    return x->use == k || (x->use < 0 && x->l[k].in_mix);
}

static struct sample *layer_wav(const char *path) {
    size_t pl = strlen(path);
    return pl > 4 && !strcasecmp(path + pl - 4, ".snd") ? snd_load(path, 0) : wav_load(path);
}

// The frames of w a layer plays, *a to *b. 1: a slice the WAV marks (sl, nsl of them).
static int layer_range(const struct xpm_layer *l, const struct sample *w, const int32_t *sl, int nsl, int32_t *a, int32_t *b) {
    *a = 0, *b = w->frames;
    int marked = l->slice >= 0 && l->slice < 128 && l->slice < nsl;
    if (marked) *a = sl[l->slice * 2], *b = sl[l->slice * 2 + 1];
    else if (l->slice != 128 && l->to > l->from) *a = l->from, *b = l->to;
    if (*a < 0 || *a >= w->frames) *a = 0;
    if (*b <= *a || *b > w->frames) *b = w->frames;
    return marked;
}

// The sound a pad keeps of w: one hit of a chain cut out, a sound of its own; else w. NULL: no memory.
static struct sample *layer_sound(struct sample *w, int marked, int32_t a, int32_t b) {
    if (!marked || (int64_t)(b - a) * 2 >= w->frames) return w;
    struct sample *cut = sample_new(b - a, w->channels, w->rate);
    if (cut) memcpy(cut->data, w->data + (size_t)a * (size_t)w->channels, (size_t)(b - a) * (size_t)w->channels * sizeof(float));
    return cut;
}

static void pad_play(struct pad_params *p, const struct xpm_pad *x) { // the envelope and how the pad plays
    p->attack_ms = x->attack_ms, p->decay_ms = x->decay_ms, p->decay_end = x->decay_end;
    p->gate = x->gate, p->mono = x->mono, p->mute_group = x->mute_group;
}

// A one-layer pad's settings, over the defaults. whole: it plays frames a..b of the sample kept
// whole, else a..b cut out.
static void layer_params(struct pad_params *p, const struct xpm_pad *x, const struct xpm_layer *l, int whole, int32_t a, int32_t b) {
    if (whole) p->start = a, p->end = b;
    int32_t off = whole ? 0 : a;
    if (l->loop_at >= a && l->loop_at < b) p->loop = l->loop_at - off, p->loop_on = 1;
    // The level, pan and tuning: the pad's and the layer's together.
    p->volume = clampi((int)lround(100.0 * x->vol / 0.707946 * l->vol), 0, 100);
    p->pan = clampi((int)lround((x->pan - 0.5 + l->pan - 0.5) * 100.0), -50, 50);
    long cents = lround(x->cents + l->cents);
    p->semi = clampi((int)(cents / 100), -36, 36), p->fine = (int)(cents % 100);
    p->reverse = l->reverse;
    pad_play(p, x);
}

// A mixed pad's sum as a sound. Over full scale (layers that peak together): brought under it, by
// *over, made up for on the pad's volume as far as it goes, so it is not clipped when played or saved.
static struct sample *mix_sound(const struct xpm_pad *x, double *over) {
    struct sample *m = sample_new(x->mix_frames, 2, ENGINE_RATE);
    if (!m) return 0;
    float peak = 0, *md = x->mix;
    for (size_t k = 0; k < (size_t)x->mix_frames * 2; k++) peak = fabsf(md[k]) > peak ? fabsf(md[k]) : peak;
    *over = peak > 0.999f ? peak / 0.999 : 1.0;
    for (size_t k = 0; k < (size_t)x->mix_frames * 2; k++) m->data[k] = (float)(md[k] / *over);
    return m;
}

static void mix_params(struct pad_params *p, const struct xpm_pad *x, double over) { // the layers' own are in the sum
    p->volume = clampi((int)lround(100.0 * x->vol / 0.707946 * sqrt(over)), 0, 100); // (the level is volume squared)
    p->pan = clampi((int)lround((x->pan - 0.5) * 100.0), -50, 50);
    long cents = lround(x->cents);
    p->semi = clampi((int)(cents / 100), -36, 36), p->fine = (int)(cents % 100);
    pad_play(p, x);
}

int disk_xpm_program_load(struct os *s, int to, const char *path, int which, int *layers, int *mixed) {
    *layers = *mixed = 0, s->mpc_missing = 0;
    char dir[700], pname[64];
    int n;
    struct xpm_pad *pads = read_kit(path, which, pname, sizeof pname, &n);
    if (!pads) return n;
    folder_of(path, dir, sizeof dir);
    for (int i = 0; i < n; i++) {
        struct xpm_pad *x = &pads[i];
        if (x->use < 0) (*mixed)++;
        else if (x->nl > 1) (*layers)++;
        for (int k = 0; k < x->nl; k++)
            if (!disk_find_sound(dir, x->l[k].sample, x->l[k].path, sizeof x->l[k].path)) x->l[k].path[0] = 0;
    }

    int loaded = 0;
    // The layers wanted: each pad's one, or those it mixes. Each WAV read once, for every layer that
    // plays it, then let go of if no pad kept it whole.
    char(*done)[XPM_LAYERS] = calloc((size_t)n + 1, sizeof *done);
    for (int i = 0; i < n && done; i++)
        for (int k = 0; k < pads[i].nl; k++) done[i][k] = !wanted(&pads[i], k);
    for (int i = 0; i < n && done; i++)
        for (int k = 0; k < pads[i].nl; k++) {
            if (done[i][k]) continue;
            const char *wp = pads[i].l[k].path;
            if (!wp[0]) {
                done[i][k] = 1, s->mpc_missing++;
                continue;
            }
            struct sample *w = layer_wav(wp);
            int32_t *sl = 0;
            int nsl = w ? wav_slices(wp, &sl) : 0;
            for (int j = i; j < n; j++)
                for (int q = 0; q < pads[j].nl; q++) {
                    struct xpm_pad *x = &pads[j];
                    struct xpm_layer *l = &x->l[q];
                    if (done[j][q] || strcmp(l->path, wp) != 0) continue;
                    done[j][q] = 1;
                    if (!w) {
                        s->mpc_missing++;
                        continue;
                    }
                    int32_t a, b;
                    int marked = layer_range(l, w, sl, nsl, &a, &b);
                    if (x->use < 0) { // into the pad's sum, made a sound when every layer is in
                        if (mix_in(x, l, w, a, b) != 0) s->mpc_missing++;
                        continue;
                    }
                    pad_name(l, x->name, sizeof x->name);
                    struct sample *use = layer_sound(w, marked, a, b);
                    if (!use) {
                        s->mpc_missing++;
                        continue;
                    }
                    x->sound = use;
                    use->refs++;
                    os_default_params(&x->params, use->frames);
                    layer_params(&x->params, x, l, use == w, a, b);
                    loaded++;
                }
            free(sl);
            if (w && w->refs == 0) sample_free(w);
        }
    // The mixed pads: their sums as sounds; the layers' level, pan and tuning are in them, the pad's on the pad.
    for (int i = 0; i < n; i++) {
        struct xpm_pad *x = &pads[i];
        if (x->use >= 0 || !x->mix) continue;
        double over;
        struct sample *m = mix_sound(x, &over);
        if (m) {
            const struct xpm_layer *first = 0;
            for (int k = 0; k < x->nl && !first; k++)
                if (x->l[k].in_mix) first = &x->l[k];
            pad_name(first, x->name, sizeof x->name);
            x->sound = m;
            m->refs++;
            os_default_params(&x->params, m->frames);
            mix_params(&x->params, x, over);
            loaded++;
        }
        free(x->mix);
    }
    free(done);
    if (loaded) {
        int keep = s->program;
        os_undo_save(s, "Load Program");
        os_program_clear(s, to);
        os_set_program(s, to);
        snprintf(s->programs[to].name, sizeof s->programs[to].name, "%.16s", pname);
        for (int i = 0; i < n; i++) {
            struct xpm_pad *x = &pads[i];
            if (!x->sound) continue;
            os_pad_load(s, x->pad, x->sound, x->name);
            x->sound->refs--; // os_pad_load now owns the reference
            s->pads[x->pad].p = x->params;
            os_pad_push(s, x->pad);
        }
        os_set_program(s, keep);
    }
    free(pads);
    return loaded;
}

// One pad's sound, as loading the program would make it; NULL: none (or its WAV is not there).
static struct sample *one_pad(struct xpm_pad *x, const char *dir, struct pad_params *p) {
    struct sample *out = 0;
    for (int k = 0; k < x->nl; k++) {
        struct xpm_layer *l = &x->l[k];
        if (!wanted(x, k) || !disk_find_sound(dir, l->sample, l->path, sizeof l->path)) continue;
        struct sample *w = layer_wav(l->path);
        if (!w) continue;
        int32_t *sl = 0, a, b;
        int nsl = wav_slices(l->path, &sl), marked = layer_range(l, w, sl, nsl, &a, &b);
        free(sl);
        if (x->use < 0) {
            mix_in(x, l, w, a, b);
        } else if ((out = layer_sound(w, marked, a, b))) {
            os_default_params(p, out->frames);
            layer_params(p, x, l, out == w, a, b);
        }
        if (out != w) sample_free(w);
    }
    double over;
    if (x->mix && (out = mix_sound(x, &over))) {
        os_default_params(p, out->frames);
        mix_params(p, x, over);
    }
    free(x->mix), x->mix = 0;
    return out;
}

int disk_xpm_pad_load(const char *path, int pad, int which, struct sample **out, struct pad_params *p) {
    *out = 0;
    char dir[700], pname[64];
    int n, got = -3;
    struct xpm_pad *pads = read_kit(path, which, pname, sizeof pname, &n);
    if (!pads) return n;
    folder_of(path, dir, sizeof dir);
    int tries = 0; // the first with a sound: not every pad's WAV looked for, in a kit without them
    for (int at = pad < 0 ? 0 : pad; at < OS_PADS && !*out && (pad < 0 || at == pad) && tries < 8; at++)
        for (int i = 0; i < n && !*out; i++)
            if (pads[i].pad == at && (tries++, *out = one_pad(&pads[i], dir, p))) got = at;
    free(pads);
    return got;
}

// ---- Saving one: a folder NAME holding NAME.xpm and a WAV for each sound ----
// Laid out field for field as MPC Software 2.x writes a drum program (taken from one MPC Beats
// 2.13 wrote), so it opens there, on an MPC One / Live / X and a Force, and here. A pad is one
// layer, its trim the layer's own (SliceIndex 129); the settings go the way loading reads them.

static int to_level(int ms) { // milliseconds to the MPC's 0..100 (the inverse of mpc_ms)
    return clampi((int)lround(sqrt(ms / 0.3)), 0, 100);
}

static void xml_escape(FILE *f, const char *t) {
    for (; *t; t++) {
        if (*t == '&') fputs("&amp;", f);
        else if (*t == '<') fputs("&lt;", f);
        else if (*t == '>') fputs("&gt;", f);
        else if (*t == '"') fputs("&quot;", f);
        else fputc(*t, f);
    }
}

// A file name of the sound's: letters, digits, space, - and _, not one already taken.
static void sound_file_name(const char *in, char names[][40], int n, char *out) {
    int j = 0;
    for (int i = 0; in[i] && j < 32; i++) {
        unsigned char c = (unsigned char)in[i];
        out[j++] = isalnum(c) || c == ' ' || c == '-' || c == '_' ? (char)c : '_';
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = 0;
    if (!j) snprintf(out, 40, "Sound");
    char base[40];
    snprintf(base, sizeof base, "%s", out);
    for (int k = 2;; k++) {
        int taken = 0;
        for (int i = 0; i < n && !taken; i++) taken = !strcasecmp(names[i], out);
        if (!taken) return;
        snprintf(out, 40, "%s %d", base, k);
    }
}

static void layer(FILE *f, int num, const char *sample, const struct pad_params *p, int32_t frames) {
    int32_t a = 0, b = 0, loop = 0;
    if (sample) {
        b = p->end > 0 && p->end <= frames ? p->end : frames;
        a = p->start >= 0 && p->start < b ? p->start : 0;
        loop = p->loop_on && p->loop >= a && p->loop < b ? p->loop : a;
    }
    fprintf(f,
            "          <Layer number=\"%d\">\n"
            "            <Active>True</Active>\n"
            "            <Volume>1.000000</Volume>\n"
            "            <Pan>0.500000</Pan>\n"
            "            <Pitch>0.000000</Pitch>\n"
            "            <TuneCoarse>0</TuneCoarse>\n"
            "            <TuneFine>0</TuneFine>\n"
            "            <VelStart>0</VelStart>\n"
            "            <VelEnd>127</VelEnd>\n"
            "            <SampleStart>0</SampleStart>\n"
            "            <SampleEnd>0</SampleEnd>\n"
            "            <LoopStart>0</LoopStart>\n"
            "            <LoopEnd>0</LoopEnd>\n"
            "            <LoopCrossfadeLength>0</LoopCrossfadeLength>\n"
            "            <LoopTune>0</LoopTune>\n"
            "            <RootNote>0</RootNote>\n"
            "            <KeyTrack>False</KeyTrack>\n"
            "            <SampleName>",
            num);
    if (sample) xml_escape(f, sample);
    fprintf(f,
            "</SampleName>\n"
            "            <PitchRandom>0.000000</PitchRandom>\n"
            "            <VolumeRandom>0.000000</VolumeRandom>\n"
            "            <PanRandom>0.000000</PanRandom>\n"
            "            <OffsetRandom>0.000000</OffsetRandom>\n"
            "            <SampleFile></SampleFile>\n"
            "            <SliceIndex>129</SliceIndex>\n"
            "            <Direction>%d</Direction>\n"
            "            <Offset>0</Offset>\n"
            "            <SliceStart>%d</SliceStart>\n"
            "            <SliceEnd>%d</SliceEnd>\n"
            "            <SliceLoopStart>%d</SliceLoopStart>\n"
            "            <SliceLoop>%d</SliceLoop>\n"
            "            <SliceLoopCrossFadeLength>0</SliceLoopCrossFadeLength>\n"
            "            <SliceTailPosition>0.500000</SliceTailPosition>\n"
            "            <SliceTailLength>0.000000</SliceTailLength>\n"
            "          </Layer>\n",
            sample && p->reverse ? 1 : 0, (int)a, (int)(b > a ? b - 1 : 0), (int)loop, sample && p->loop_on ? 1 : 0);
}

static void instrument(FILE *f, int num, const char *sample, const struct pad_params *p, int32_t frames) {
    static const struct pad_params none = {.volume = 100, .vel_sens = 100};
    if (!sample) p = &none;
    double vol = 0.707946 * clampi(p->volume, 0, 100) / 100.0, pan = 0.5 + clampi(p->pan, -50, 50) / 100.0;
    int gate = sample && p->gate;
    double attack = to_level(p->attack_ms) / 100.0, decay, sustain = 1.0, release = 0;
    int decay_end = 1, ad = !gate;
    if (gate) release = to_level(p->decay_ms) / 100.0; // held: Decay is its release
    if (gate || p->decay_ms <= 0) decay = 0.05;          // END with the default: to the end
    else decay = to_level(p->decay_ms) / 100.0, decay_end = p->decay_end;
    fprintf(f,
            "      <Instrument number=\"%d\">\n"
            "        <CueBusEnable>False</CueBusEnable>\n"
            "        <AudioRoute>\n"
            "          <AudioRoute>0</AudioRoute>\n"
            "          <AudioRouteSubIndex>0</AudioRouteSubIndex>\n"
            "          <AudioRouteChannelBitmap>3</AudioRouteChannelBitmap>\n"
            "          <InsertsEnabled>True</InsertsEnabled>\n"
            "        </AudioRoute>\n"
            "        <Send1>0.000000</Send1>\n"
            "        <Send2>0.000000</Send2>\n"
            "        <Send3>0.000000</Send3>\n"
            "        <Send4>0.000000</Send4>\n"
            "        <Volume>%f</Volume>\n"
            "        <Mute>False</Mute>\n"
            "        <Solo>False</Solo>\n"
            "        <Pan>%f</Pan>\n"
            "        <AutomationFilter>1</AutomationFilter>\n"
            "        <FilterKeytrack>0.000000</FilterKeytrack>\n"
            "        <FilterType>2</FilterType>\n"
            "        <Cutoff>1.000000</Cutoff>\n"
            "        <Resonance>0.000000</Resonance>\n"
            "        <FilterEnvAmt>0.000000</FilterEnvAmt>\n"
            "        <AfterTouchToFilter>0.000000</AfterTouchToFilter>\n"
            "        <VelocityToFilter>0.000000</VelocityToFilter>\n"
            "        <VelocityToFilterEnvelope>0.000000</VelocityToFilterEnvelope>\n"
            "        <VelocityToStart>0.000000</VelocityToStart>\n"
            "        <VelocityToFilterAttack>0.000000</VelocityToFilterAttack>\n"
            "        <FilterAttack>0.000000</FilterAttack>\n"
            "        <FilterDecay>0.047244</FilterDecay>\n"
            "        <FilterSustain>1.000000</FilterSustain>\n"
            "        <FilterRelease>0.000000</FilterRelease>\n"
            "        <FilterAttackCurve>0.375000</FilterAttackCurve>\n"
            "        <FilterDecayCurve>0.375000</FilterDecayCurve>\n"
            "        <FilterReleaseCurve>0.375000</FilterReleaseCurve>\n"
            "        <FilterHold>0.000000</FilterHold>\n"
            "        <FilterDecayType>True</FilterDecayType>\n"
            "        <FilterADEnvelope>True</FilterADEnvelope>\n"
            "        <VolumeHold>0.000000</VolumeHold>\n"
            "        <VolumeDecayType>%s</VolumeDecayType>\n"
            "        <VolumeADEnvelope>%s</VolumeADEnvelope>\n"
            "        <VolumeAttack>%f</VolumeAttack>\n"
            "        <VolumeDecay>%f</VolumeDecay>\n"
            "        <VolumeSustain>%f</VolumeSustain>\n"
            "        <VolumeRelease>%f</VolumeRelease>\n"
            "        <VolumeAttackCurve>0.375000</VolumeAttackCurve>\n"
            "        <VolumeDecayCurve>0.375000</VolumeDecayCurve>\n"
            "        <VolumeReleaseCurve>0.375000</VolumeReleaseCurve>\n"
            "        <PitchHold>0.000000</PitchHold>\n"
            "        <PitchDecayType>True</PitchDecayType>\n"
            "        <PitchADEnvelope>True</PitchADEnvelope>\n"
            "        <PitchAttack>0.000000</PitchAttack>\n"
            "        <PitchDecay>0.047244</PitchDecay>\n"
            "        <PitchSustain>1.000000</PitchSustain>\n"
            "        <PitchRelease>0.000000</PitchRelease>\n"
            "        <PitchAttackCurve>0.375000</PitchAttackCurve>\n"
            "        <PitchDecayCurve>0.375000</PitchDecayCurve>\n"
            "        <PitchReleaseCurve>0.375000</PitchReleaseCurve>\n"
            "        <PitchEnvAmount>0.500000</PitchEnvAmount>\n"
            "        <VelocityToPitch>0.000000</VelocityToPitch>\n"
            "        <VelocityToVolumeAttack>0.000000</VelocityToVolumeAttack>\n"
            "        <VelocitySensitivity>%f</VelocitySensitivity>\n"
            "        <VelocityToPan>0.000000</VelocityToPan>\n"
            "        <RandomizationScale>1.000000</RandomizationScale>\n"
            "        <AttackRandom>0.000000</AttackRandom>\n"
            "        <DecayRandom>0.000000</DecayRandom>\n"
            "        <CutoffRandom>0.000000</CutoffRandom>\n"
            "        <ResonanceRandom>0.000000</ResonanceRandom>\n"
            "        <LFO LfoNum=\"0\">\n"
            "          <Type>Triangle</Type>\n"
            "          <Rate>0.500000</Rate>\n"
            "          <Sync>0</Sync>\n"
            "          <Reset>True</Reset>\n"
            "          <LfoPitch>0.000000</LfoPitch>\n"
            "          <LfoCutoff>0.000000</LfoCutoff>\n"
            "          <LfoVolume>0.000000</LfoVolume>\n"
            "          <LfoPan>0.000000</LfoPan>\n"
            "        </LFO>\n"
            "        <DrumPadEffects>\n"
            "          <DrumPadEffect Num=\"0\" Parameter=\"0.0\" Type=\"0\"/>\n"
            "          <DrumPadEffect Num=\"1\" Parameter=\"0.0\" Type=\"9\"/>\n"
            "          <DrumPadEffect Num=\"2\" Parameter=\"0.0\" Type=\"1\"/>\n"
            "          <DrumPadEffect Num=\"3\" Parameter=\"0.0\" Type=\"2\"/>\n"
            "          <DrumPadEffect Num=\"4\" Parameter=\"0.0\" Type=\"3\"/>\n"
            "          <DrumPadEffect Num=\"5\" Parameter=\"0.0\" Type=\"7\"/>\n"
            "          <DrumPadEffect Num=\"6\" Parameter=\"0.0\" Type=\"4\"/>\n"
            "          <DrumPadEffect Num=\"7\" Parameter=\"0.0\" Type=\"13\"/>\n"
            "        </DrumPadEffects>\n"
            "        <TuneCoarse>%d</TuneCoarse>\n"
            "        <TuneFine>%d</TuneFine>\n"
            "        <Mono>%s</Mono>\n"
            "        <Polyphony>%d</Polyphony>\n"
            "        <LowNote>0</LowNote>\n"
            "        <HighNote>127</HighNote>\n"
            "        <IgnoreBaseNote>False</IgnoreBaseNote>\n"
            "        <ZonePlay>1</ZonePlay>\n"
            "        <MuteGroup>%d</MuteGroup>\n"
            "        <MuteTarget1>0</MuteTarget1>\n"
            "        <MuteTarget2>0</MuteTarget2>\n"
            "        <MuteTarget3>0</MuteTarget3>\n"
            "        <MuteTarget4>0</MuteTarget4>\n"
            "        <SimultTarget1>0</SimultTarget1>\n"
            "        <SimultTarget2>0</SimultTarget2>\n"
            "        <SimultTarget3>0</SimultTarget3>\n"
            "        <SimultTarget4>0</SimultTarget4>\n"
            "        <TriggerMode>%d</TriggerMode>\n"
            "        <WarpTempo>120.000000</WarpTempo>\n"
            "        <BpmLock>True</BpmLock>\n"
            "        <WarpEnable>False</WarpEnable>\n"
            "        <StretchPercentage>100</StretchPercentage>\n"
            "        <Layers>\n",
            num, vol, pan, decay_end ? "True" : "False", ad ? "True" : "False", attack, decay, sustain, release,
            clampi(p->vel_sens, 0, 100) / 100.0, clampi(p->semi, -36, 36), clampi(p->fine, -99, 99), p->mono ? "True" : "False",
            p->mono ? 1 : 0, clampi(p->mute_group, 0, 32), gate ? 2 : 0);
    for (int l = 1; l <= 4; l++) layer(f, l, l == 1 ? sample : 0, p, frames);
    fputs("        </Layers>\n      </Instrument>\n", f);
}

int disk_xpm_program_save(struct os *s, int prog, const char *dir, const char *name, int *sounds) {
    *sounds = 0;
    if (prog < 0 || prog >= OS_PROGRAMS) return -1;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    const struct os_pad *pads = s->programs[prog].pads;
    // Each sound once, a WAV named after the first pad that plays it.
    char(*names)[40] = calloc(OS_PADS, sizeof *names);
    int *file_of = calloc(OS_PADS, sizeof *file_of);
    if (!names || !file_of) return free(names), free(file_of), -1;
    int n = 0, ok = 1;
    char path[1000];
    for (int i = 0; i < OS_PADS && ok; i++) {
        file_of[i] = -1;
        if (!pads[i].s) continue;
        for (int j = 0; j < i && file_of[i] < 0; j++)
            if (pads[j].s == pads[i].s) file_of[i] = file_of[j];
        if (file_of[i] >= 0) continue;
        sound_file_name(pads[i].name, names, n, names[n]);
        snprintf(path, sizeof path, "%s/%s.WAV", dir, names[n]);
        ok = wav_save(path, pads[i].s, 24) == 0;
        file_of[i] = n++;
    }
    *sounds = n;
    snprintf(path, sizeof path, "%s/%s.xpm", dir, name);
    FILE *f = ok ? fopen(path, "wb") : 0;
    if (f) {
        fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n\n<MPCVObject>\n  <Version>\n    <File_Version>2.1</File_Version>\n"
              "    <Application>MPC-V</Application>\n    <Application_Version>2.13.0.14</Application_Version>\n"
              "    <Platform>Windows</Platform>\n  </Version>\n  <Program type=\"Drum\">\n    <ProgramName>",
              f);
        xml_escape(f, s->programs[prog].name[0] ? s->programs[prog].name : name);
        fputs("</ProgramName>\n    <ProgramPads-v2.10>{\n    &quot;ProgramPads-v2.10&quot;: {\n"
              "        &quot;Universal&quot;: {\n            &quot;value0&quot;: true\n        },\n"
              "        &quot;Type&quot;: {\n            &quot;value0&quot;: 4\n        },\n"
              "        &quot;universalPad&quot;: 7775,\n        &quot;pads&quot;: {\n",
              f);
        for (int i = 0; i < 128; i++) fprintf(f, "            &quot;value%d&quot;: 0%s\n", i, i < 127 ? "," : "");
        fputs("        },\n        &quot;UnusedPads&quot;: {\n            &quot;value0&quot;: 1\n        }\n    }\n}</ProgramPads-v2.10>\n"
              "    <CueBusEnable>False</CueBusEnable>\n    <AudioRoute>\n      <AudioRoute>2</AudioRoute>\n"
              "      <AudioRouteSubIndex>0</AudioRouteSubIndex>\n      <AudioRouteChannelBitmap>3</AudioRouteChannelBitmap>\n"
              "      <InsertsEnabled>True</InsertsEnabled>\n    </AudioRoute>\n    <Send1>0.000000</Send1>\n    <Send2>0.000000</Send2>\n"
              "    <Send3>0.000000</Send3>\n    <Send4>0.000000</Send4>\n    <Volume>0.707946</Volume>\n    <Mute>False</Mute>\n"
              "    <Solo>False</Solo>\n    <Pan>0.500000</Pan>\n    <AutomationFilter>1</AutomationFilter>\n    <Pitch>0.000000</Pitch>\n"
              "    <TuneCoarse>0</TuneCoarse>\n    <TuneFine>0</TuneFine>\n    <Mono>False</Mono>\n    <Program_Polyphony>0</Program_Polyphony>\n"
              "    <PortamentoTime>0.000000</PortamentoTime>\n    <PortamentoLegato>False</PortamentoLegato>\n"
              "    <PortamentoQuantized>False</PortamentoQuantized>\n    <Program.Xfader.Route>0</Program.Xfader.Route>\n    <Instruments>\n",
              f);
        for (int i = 0; i < 128; i++) {
            const struct os_pad *pd = i < OS_PADS ? &pads[i] : 0;
            int has = pd && pd->s;
            instrument(f, i + 1, has ? names[file_of[i]] : 0, has ? &pd->p : 0, has ? pd->s->frames : 0);
        }
        fputs("    </Instruments>\n    <PadNoteMap>\n", f);
        for (int i = 0; i < 128; i++) // the notes our pads play, so a sequence's notes find the same sounds
            fprintf(f, "      <PadNote number=\"%d\">\n        <Note>%d</Note>\n      </PadNote>\n", i + 1, clampi(seq_pad_note(i), 0, 127));
        fputs("    </PadNoteMap>\n    <PadGroupMap>\n", f);
        for (int i = 0; i < 128; i++) fprintf(f, "      <PadGroup number=\"%d\">\n        <Group>0</Group>\n      </PadGroup>\n", i + 1);
        fputs("    </PadGroupMap>\n    <QLinkAssignments/>\n  </Program>\n</MPCVObject>\n", f);
        ok = !ferror(f);
        fflush(f);
        fsync(fileno(f));
        ok &= fclose(f) == 0;
    } else ok = 0;
    free(names), free(file_of);
    return ok ? 0 : -1;
}
