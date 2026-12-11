// The Ensoniq ES5510 ("ESP"), the ASR-10's effects chip, as the converted effect programs need it.
// Each ASR-10 effect is its ESP program turned into C by tools/esp2c.py (one function, the
// program's instructions written out in order); this is the state those functions share and the
// chip's arithmetic, kept exactly as the chip does it (24-bit registers, a 48-bit multiplier
// accumulator, 16-bit delay memory), so a converted effect gives the same samples as the ASR-10.
#pragma once
#include <stdint.h>

#define ESP_DIL 0x100   // DIL as an operand
#define ESP_TRASH 0x101 // results that go to no register

struct esp {
    int32_t g[0x102];  // 0x00-0xBF the GPRs; 0xC0-0xFF copies of the special registers; ESP_DIL
    int16_t *dram;     // the delay memory, (memmask >> memshift) + 1 words
    int64_t machl;
    int mac_ovf, memshift, mulshift, dol_count, mw, aw;
    uint8_t ccr, cmr;
    int16_t dil, dol[2], ser[8]; // ser: 0L 0R 1L 1R 2L 2R 3L 3R
    int32_t dlength, abase, bbase, dbase, sigreg, memmask, memincrement;
    int32_t mc, md, aa, ab;    // the multiplier and ALU operations pending at the end of a frame
    int32_t addr[160];         // each instruction's RAM address, from its last run
};

// An effect as converted: its program's starting registers.
struct esp_image {
    int32_t gpr[0xc0];
    int32_t dlength, abase, bbase, dbase, sigreg;
    int memshift;
    uint8_t ccr, cmr;
};

void esp_load(struct esp *e, const struct esp_image *im, int16_t *dram); // dram: esp_dram_words(im) words, cleared
static inline uint32_t esp_dram_words(const struct esp_image *im) {
    return ((0x00ffffffu & ~(0x00ffffffu >> (24 - im->memshift))) >> im->memshift) + 1;
}
void esp_write_reg(struct esp *e, int reg, int32_t v); // a special register (0xEA-0xFB), as the chip
static inline void esp_in(struct esp *e, int i, int16_t v) { e->ser[i] = v; e->g[234 + (i ^ 1)] = (int32_t)((uint32_t)(int32_t)v << 8); }

enum { ESP_N = 1 << 7, ESP_C = 1 << 6, ESP_V = 1 << 5, ESP_LT = 1 << 4, ESP_Z = 1 << 3, ESP_NOT = 1 << 2 };
#define ESP_FLAGS (ESP_N | ESP_C | ESP_V | ESP_LT | ESP_Z)

static inline int32_t esp_sext24(int32_t v) { return (int32_t)((uint32_t)v << 8) >> 8; }
static inline int64_t esp_sext48(int64_t v) { return (int64_t)((uint64_t)v << 16) >> 16; }
static inline uint8_t esp_flag(uint8_t c, uint8_t f, int s) { return s ? (uint8_t)(c | f) : (uint8_t)(c & ~f); }
static inline int32_t esp_add(int32_t a, int32_t b, uint8_t *f) {
    uint32_t r = (uint32_t)a + (uint32_t)b;
    uint32_t c = (r >> 24) & 1, n = (r >> 23) & 1, z = (r & 0x00ffffff) == 0;
    uint32_t v = ((~((uint32_t)a ^ (uint32_t)b) & ((uint32_t)a ^ r)) >> 23) & 1;
    *f = (uint8_t)((*f & ~(ESP_C | ESP_N | ESP_Z | ESP_V | ESP_LT)) | (c << 6) | (n << 7) | (z << 3) | (v << 5) | ((n ^ v) << 4));
    return (int32_t)(r & 0x00ffffff);
}
static inline int32_t esp_sat(int32_t x, uint8_t *f, int neg) {
    if (!(*f & ESP_V)) return x;
    *f = esp_flag(*f, ESP_N, neg);
    *f &= (uint8_t)~ESP_Z;
    return neg ? 0x00800000 : 0x007fffff;
}
static inline int32_t esp_neg(int32_t v) { return ((v ^ 0x00ffffff) + 1) & 0x00ffffff; }
static inline int32_t esp_asl(int32_t x, int sh, uint8_t *f) {
    int64_t s = (int64_t)esp_sext24(x & 0x00ffffff) << sh;
    int ov = s > 0x007fffffLL || s < -0x00800000LL;
    int32_t r = ov ? (s < 0 ? 0x00800000 : 0x007fffff) : ((int32_t)s & 0x00ffffff);
    *f = esp_flag(*f, ESP_V, ov);
    *f = esp_flag(*f, ESP_N, (r & 0x00800000) != 0);
    *f = esp_flag(*f, ESP_Z, (r & 0x00ffffff) == 0);
    return r;
}
// The ALU: op is a constant in the converted programs, so each use compiles to its one case.
static inline int32_t esp_alu(int op, int32_t a, int32_t b, uint8_t *f) {
    int32_t t;
    switch (op) {
    case 0x0: t = esp_add(a, b, f); return esp_sat(t, f, (a & 0x00800000) != 0);
    case 0x1: t = esp_add(a, esp_neg(b), f); return esp_sat(t, f, (a & 0x00800000) != 0);
    case 0x2: return esp_add(a, b, f);
    case 0x3: return esp_add(a, esp_neg(b), f);
    case 0x4: esp_add(a, esp_neg(b), f); return a;
    case 0x5: a &= b; *f = esp_flag(*f, ESP_N, (a & 0x00800000) != 0); *f = esp_flag(*f, ESP_Z, a == 0); return a;
    case 0x6: a |= b; *f = esp_flag(*f, ESP_N, (a & 0x00800000) != 0); *f = esp_flag(*f, ESP_Z, a == 0); return a;
    case 0x7: a ^= b; *f = esp_flag(*f, ESP_N, (a & 0x00800000) != 0); *f = esp_flag(*f, ESP_Z, a == 0); return a;
    case 0x8: { *f &= (uint8_t)~ESP_N; int n = (b & 0x00800000) != 0; *f = esp_flag(*f, ESP_C, n); return n ? (0x00ffffff ^ b) : b; }
    case 0x9: return b;
    case 0xa: return esp_asl(b, 2, f);
    case 0xb: return esp_asl(b, 8, f);
    case 0xc: *f &= (uint8_t)~ESP_N; *f = esp_flag(*f, ESP_C, (b & 0x100) != 0); return (b << 15) & 0x007fffff;
    case 0xd: return esp_add(0x007fffff, esp_neg(b), f);
    case 0xe: *f = esp_flag(*f, ESP_N, (b & 0x00800000) != 0); *f = esp_flag(*f, ESP_C, (b & 1) != 0); return (b >> 1) | (b & 0x00800000);
    }
    return 0;
}
