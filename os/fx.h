// Effects, shared by Print Effects (PAD FX: one effect printed onto a pad's sound) and Input
// Effects (KNOB FX: a chain of up to seven on the live input). Each has three controls, set
// 0..127 like the knobs. All run at 44.1 kHz, in stereo, a block at a time.
//
// They are digital models inspired by the units they are named for: each aims for the
// character of the original (how it clips, its EQ, how it moves), not a copy of its circuit.
#pragma once
#include <stdatomic.h>
#include <stddef.h>

enum {
    FX_OFF,
    // Reverbs: Decay, Tone, Mix
    FX_MPC_HALL, FX_ROOM, FX_PLATE, FX_SPRING, FX_SNARE, FX_GATED,
    // Delays
    FX_DUB, FX_DDL, FX_TAPE, FX_ANALOG, FX_PINGPONG, FX_SLAP,
    // Modulation
    FX_JUNO, FX_UNIVIBE, FX_DP4, FX_MXR_PH, FX_SMALLSTONE, FX_FLANGER, FX_RHODES, FX_AUTOWAH,
    // Drive and dynamics
    FX_KLON, FX_OD1, FX_DS1, FX_DYNACOMP, FX_CS3, FX_GATE,
    // Amps and EQ
    FX_BASSMAN, FX_AC30, FX_FENDER_EQ, FX_EQ3,
    // Added later, kept at the end so saved numbers stay valid. Their places in the lists are
    // set by the display order in fx.c.
    FX_WAH, FX_SPEAKER,
    FX_PARAM_EQ, FX_EQ_KICK, FX_EQ_SNARE, FX_EQ_HAT, FX_EQ_CLAP, FX_EQ_TOM, FX_EQ_808,
    FX_VINYL,
    FX_JTM45, FX_FUZZ, FX_JC, FX_DC30, FX_MFC42, FX_B15,
    FX_STEREO, // STEREO ENHANCER: one side a few ms later (the Haas effect), a mono sound made wide
    FX_OURS,   // ours end here; the ported ASR-10 effects follow, in asr.c's ASR_FX order
    FX_A_HALL = FX_OURS, // ROM-01 HALL REVERB
    FX_A_LAST = FX_OURS + 49, // ROM-50 VAN DER POL: ROM-n is FX_OURS + n - 1
    FX_COUNT
};
#define FX_PARAMS 32 // the most controls an effect has: 3 for ours, more for an ASR-10 effect

// Categories, in the order Print Effects scrolls them: Reverb first, then EQ, then Delay.
enum { FXC_REVERB, FXC_EQ, FXC_DELAY, FXC_MOD, FXC_DRIVE, FXC_AMP, FX_CATS };
const char *fx_cat_name(int c); // "REVERB"
int fx_cat_of(int type);
int fx_cat_first(int c); // the first effect of a category, in display order
// The effect d places on from `type` in display order, staying within category `cat`, or with
// cat < 0 across all of them (FX_OFF before the first). Stops at the ends.
int fx_step(int type, int d, int cat);

struct fx_state;

struct fx {
    int type;
    int p[FX_PARAMS];    // the controls: ours three, 0..127; an ASR-10 effect's in its own ranges
    int send;            // run as a send effect (ASR-10: its dry part switched off)
    double bpm;          // for delay times synced to the tempo
    struct fx_state *st; // its buffers, from fx_new
};

const char *fx_name(int type);                 // "JUNO CHORUS"
const char *fx_short(int type);                // "Juno": for naming printed sounds
const char *fx_param_name(int type, int i);    // "Mode"
int fx_param_default(int type, int i);
// A control's value as shown: "I+II", "1/8D", "-6dB", "64".
void fx_param_text(int type, int i, int v, double bpm, char *b, size_t n);
// How long the effect rings on after the sound stops, for printing (AUTO tail).
double fx_tail_seconds(const struct fx *f);

struct fx *fx_new(void);       // its buffers are big enough for any effect. NULL: no memory.
void fx_free(struct fx *f);
void fx_set(struct fx *f, int type); // a type, its controls at their defaults, its state cleared
void fx_reset(struct fx *f);         // clears the state (echoes, reverb), keeps the controls
// Processes frames interleaved stereo in place.
void fx_process(struct fx *f, float *buf, int frames);
// As a send effect (Track FX): only what the effect adds comes back, the dry part taken out,
// so a send level of 0 is silence and the track itself is never doubled.
void fx_process_send(struct fx *f, float *buf, int frames);

// ---- The Input Effects chain ----

#define FX_SLOTS 9

// What the chain takes from the input: one side to both (a guitar in one jack), both, or the
// built-in mic.
enum { FXIN_MONO_L, FXIN_MONO_R, FXIN_STEREO, FXIN_MIC, FXIN_USB, FXIN_INST, FXIN_COUNT }; // USB: a computer's audio, in stereo;
// INST: a guitar or bass straight into the line jack, mono, through the instrument stage
// Where the chain works: on the input (INPUT), as nine send effects for the track mixer
// (TRACK, each slot its own send), or on one pad's sound (PAD).
enum { FXM_INPUT, FXM_TRACK, FXM_PAD, FXM_COUNT };

struct fx_chain {
    atomic_int on;    // Input Effect ON: the input goes through the chain before it is heard or recorded
    atomic_int input; // FXIN_*
    atomic_int mode;  // FXM_*
    atomic_int type[FX_SLOTS], p[FX_SLOTS][FX_PARAMS]; // set by the UI thread
    atomic_int bpm10;
    _Atomic float load; // the share of each audio block the chain took, 0..1
    struct fx *slot[FX_SLOTS]; // the audio thread's own, following type and p
    // The instrument stage (Input INST): on, its gain in dB (0..30) and Bright (0..100).
    atomic_int inst, inst_gain, inst_bright;
    float inst_z[8];     // its filters' state (audio thread)
    int inst_set_gain, inst_set_bright; // what the filters were last set for
    float inst_c[2][5];  // the high-pass and the bright peak, as biquads
    struct fx_rack *rack; // FX Routing RACK: the send buses, or NULL (CLASSIC only)
};

int fx_chain_init(struct fx_chain *c); // 0, or -1 when there is no memory for its buffers
// Audio thread: buf (the input) through the input select and every slot in order; the time it
// took is in c->load. Call only with the chain on.
void fx_chain_process(struct fx_chain *c, float *buf, int frames);
// Audio thread, before anything else when Input is INST: the jack's tip (left) alone, to both
// sides; a high-pass under the instrument's range; Bright, a resonant lift around 3.5 kHz that
// puts back some of what a passive pickup loses into a line input; the gain; and a soft limit,
// so a hard-played note never clips the converter's full scale.
void fx_instrument(struct fx_chain *c, float *buf, int frames);
// ---- Insert effects ----
//
// Effects in a track's channel, in series: its sound goes through them and out, before its fader,
// pan and sends. Eight insert slots in all, shared by every track however you like: an effect
// uses as many as it costs to run (fx_insert_weight: 1 light, 2 medium, 4 a reverb), so the load
// stays bounded whatever is chosen. Up to 8 inserts; a track's run in the order of `pos`.
#define FX_INSERTS 8
#define FX_INSERT_SLOTS 8
struct fx_inserts {
    atomic_int track[FX_INSERTS]; // 1 + the track, or 0: free
    atomic_int pos[FX_INSERTS];   // its place in that track's chain
    atomic_int type[FX_INSERTS], p[FX_INSERTS][FX_PARAMS];
    atomic_int bpm10;
    _Atomic float load[FX_INSERTS]; // each slot's share of an audio block, 0..1 (peak, falling slowly)
    struct fx *slot[FX_INSERTS];  // the audio thread's own, following type and p
    int was_track[FX_INSERTS];    // the audio thread's own: the track each was last seen on
};
int fx_inserts_init(struct fx_inserts *ins); // 0, or -1 with no memory for their buffers
void fx_inserts_free(struct fx_inserts *ins);
int fx_insert_weight(int type);              // the insert slots it uses: 1, 2 or 4 (a reverb)
// Audio thread: a track's sound through its inserts, in order.
void fx_inserts_process(struct fx_inserts *ins, int track, float *buf, int frames);

// Audio thread, after the voices: TRACK, each slot on its send bus, its return added to out;
// PAD, the pad's bus through the chain into out. buses[i] for slot i, buses[FX_SLOTS] the pad.
void fx_chain_buses(struct fx_chain *c, float *const *buses, float *out, int frames);

// ---- The FX Rack (FX Routing: RACK) ----
//
// Three send buses, A, B and C, one for each K knob on the mixer: every track has a send to each.
// A bus is one effect, giving back only what it adds (the dry part taken out, as a send effect
// does). Its Return (100 unless set) is how much comes back into the mix.
//
// One budget for every effect wherever it sits: RACK_MAX_UNITS in all (the bus effects and the
// insert effects together), no limit on ASR-10 ones (the Effects page warns when the CPU runs high). Each unit's time is
// measured as it runs and shown, so the limits can be raised later from what the device shows.
#define RACK_BUSES 3
#define RACK_BUS_SLOTS 1 // SIMPLE: one effect a bus (room for a chain later)
#define RACK_MAX_UNITS 16
#define RACK_PARAMS FX_PARAMS // shown three to a page (K1-K3)
struct fx_rack {
    atomic_int on; // FX Routing RACK: the sends go to the buses
    atomic_int type[RACK_BUSES][RACK_BUS_SLOTS], p[RACK_BUSES][RACK_BUS_SLOTS][RACK_PARAMS];
    atomic_int ret[RACK_BUSES]; // Return, 0..100
    atomic_int bpm10;
    _Atomic float load[RACK_BUSES][RACK_BUS_SLOTS]; // each unit's share of an audio block, 0..1 (peak, falling slowly)
    struct fx *slot[RACK_BUSES][RACK_BUS_SLOTS];  // the audio thread's own, following type and p
};
int fx_rack_init(struct fx_rack *r); // 0, or -1 with no memory for the buffers
void fx_rack_free(struct fx_rack *r);
void fx_rack_copy(struct fx_rack *to, const struct fx_rack *from); // the settings only
int fx_is_asr(int type); // an ASR-10 effect
int fx_has_asr(void);     // the ASR-10 effects are in this build
int fx_known(int type);   // an effect this build has (not FX_OFF)
int fx_step_classic(int type, int d, int cat); // CLASSIC: ours then the ASR-10's; cat -1 all, FX_CATS the ASR-10's
int fx_cat_classic(int type);                  // fx_cat_of, or FX_CATS for an ASR-10 effect
int fx_param_count(int type); // its controls: 3 for ours, more for an ASR effect (in pages of 3)
int fx_param_lo(int type, int i); // a control's range: 0..127 for ours
int fx_param_hi(int type, int i);
// An ASR-10 effect's VAR (control 0) chosen: every control set to that variation's values.
void fx_asr_variation(int type, int var, int *p);
int fx_param_clamp(int type, int i, int v);   // into its range
int fx_param_from127(int type, int i, int v); // a knob or the slider (0..127) to its range
int fx_param_to127(int type, int i, int v);
// Audio thread: each bus (buses[0..2], the sends) through its chain, the return added to out.
void fx_rack_process(struct fx_rack *r, float *const *buses, float *out, int frames);
