// The ASR-10's own effects, ported: each one is its ESP program converted to C (asr_*.c, made by
// tools/asr/esp2c.py from the program the ASR-10 loads), run at the ASR-10's rate, and its
// parameters, named and ranged as the ASR-10 shows them, set into the program's registers the way
// the ASR-10's OS does (read from the ASR-10 as each value was set).
//
// Our sound goes in on the ASR-10's BUS1; the effect's own output (its dry and wet, per its MIX)
// comes back. As a send effect the dry part is switched off in the program, so only the wet returns.
#pragma once
#include <stdint.h>
#include "esp.h"

#define ASR_PARAMS 32 // the most any ASR effect has (= FX_PARAMS)
#define ASR_DRAM 65536 // delay memory words: the ASR-10 effects address 64K (memshift 8)
#define ASR_VARS 8

struct asr_param {
    const char *name; // "DECAY TIME", as the ASR-10 shows it
    int lo, hi, def;
    int fmt;          // ASRF_*
    const char *const *list; // ASRF_LIST: each value's text (lo 0)
};
enum { ASRF_NUM, ASRF_SIGNED, ASRF_VAR, ASRF_LIST }; // 40, +6, "1 FAVORITE REVERB", "OUT-OF-PHASE"

// A control's registers: for each of its values (from lo), the registers the ASR-10's OS set.
struct asr_ctl {
    int nregs;
    const uint8_t *regs;
    const int32_t *tab; // tab[(value - lo) * nregs + k] for regs[k]
};
extern const char *const ASR_INPUTS[]; // "BUS1", "BUS2", "BUS1+2": where our sound goes in

struct asr_fx {
    const char *name;  // "HALL REVERB"
    int rom;           // its ROM number on the ASR-10 (ROM-01)
    int rate;          // the rate it runs at: 29762 (the ASR-10's 30 kHz) or 44100 (its 44KHZ effects)
    const struct esp_image *image;
    void (*frame)(struct esp *e);
    int nparams;       // parameter 0 is always VAR, the ASR-10's variation
    const struct asr_param *param;
    int nvars;
    const char *const *var_name;     // "FAVORITE REVERB"
    const int16_t (*var)[ASR_PARAMS]; // each variation's values (VAR itself not used)
    // Sets the registers for these values. send: the dry part off (a send effect's wet only).
    void (*apply)(struct esp *e, const int *p, int send);
    // Or, with apply 0, from tables: each variation's own registers (vregs, vimg[var * nvregs + k]),
    // then each control changed from its variation's value, its table's row.
    const struct asr_ctl *ctl;
    int nvregs;
    const uint8_t *vregs;
    const int32_t *vimg;
    int ndry;            // as a send effect: these (the dry parts of each bus's mix) to 0
    const uint8_t *dry;
    int in_param;        // the INPUT control's index (BUS1, BUS2, BUS1+2), or 0: BUS1
};
void asr_apply(const struct asr_fx *a, struct esp *e, const int *p, int send);

extern const struct asr_fx ASR_FX[];
extern const int ASR_COUNT;

// A value as the ASR-10 shows it: "40", "+6", "1 FAVORITE REVERB"
void asr_param_text(const struct asr_fx *a, int i, int v, char *b, int n);
