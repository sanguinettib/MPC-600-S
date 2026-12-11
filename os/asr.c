// The ported ASR-10 effects: see asr.h.
#include "asr.h"
#include <stdio.h>

static int clampi(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

const char *const ASR_INPUTS[] = {"BUS1", "BUS2", "BUS1+2"};

// The effects themselves are Ensoniq's programs and tables, and are not in the public repository:
// asr_hall.c, asr_hall_params.inc, asr_hall_tab.inc (ROM-01), asr_rNN.c and asr_gen.inc (ROM-02 to
// ROM-50). With them beside this file the Makefile sets HAVE_ASR and they are built in; without,
// there are none, and the Effects pages have our own effects only.
#ifdef HAVE_ASR
// ---- ROM-01 HALL REVERB ----

#include "asr_hall_tab.inc"

// ---- ROM-02 to ROM-50: from tables ----

#include "asr_gen.inc"

const struct asr_fx ASR_FX[] = {
    {"HALL REVERB", 1, 29762, &asr_hall_image, asr_hall_frame, H_COUNT, HALL_P, 4, HALL_VN, HALL_V, hall_apply, 0, 0, 0, 0, 0, 0, 0},
    ASR_GEN_ENTRIES
};

const int ASR_COUNT = (int)(sizeof ASR_FX / sizeof ASR_FX[0]);
#else
const struct asr_fx ASR_FX[1] = {{0}};
const int ASR_COUNT = 0;
#endif

void asr_apply(const struct asr_fx *a, struct esp *e, const int *p, int send) {
    if (a->apply) {
        a->apply(e, p, send);
        return;
    }
    int v = clampi(p[0], 0, a->nvars - 1);
    for (int k = 0; k < a->nvregs; k++) e->g[a->vregs[k]] = a->vimg[v * a->nvregs + k];
    for (int i = 1; i < a->nparams; i++) {
        const struct asr_ctl *c = &a->ctl[i];
        if (!c->nregs || p[i] == a->var[v][i]) continue; // as the variation has it
        int x = clampi(p[i], a->param[i].lo, a->param[i].hi) - a->param[i].lo;
        for (int k = 0; k < c->nregs; k++) e->g[c->regs[k]] = c->tab[x * c->nregs + k];
    }
    for (int k = 0; send && k < a->ndry; k++) e->g[a->dry[k]] = 0;
}

void asr_param_text(const struct asr_fx *a, int i, int v, char *b, int n) {
    if (!a || i < 0 || i >= a->nparams) {
        snprintf(b, (size_t)n, "--");
        return;
    }
    const struct asr_param *p = &a->param[i];
    if (p->fmt == ASRF_VAR) snprintf(b, (size_t)n, "%d %s", v + 1, v >= 0 && v < a->nvars ? a->var_name[v] : "");
    else if (p->fmt == ASRF_SIGNED) snprintf(b, (size_t)n, "%+d", v);
    else if (p->fmt == ASRF_LIST) snprintf(b, (size_t)n, "%s", p->list && v >= p->lo && v <= p->hi ? p->list[v] : "--");
    else snprintf(b, (size_t)n, "%d", v);
}
