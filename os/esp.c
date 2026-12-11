// The ES5510 state shared by the converted ASR-10 effects: see esp.h.
#include "esp.h"
#include <string.h>

static int low_ones(int32_t x) {
    int n = 0;
    while ((x & 1) == 1) n++, x >>= 1;
    return n;
}

void esp_write_reg(struct esp *e, int reg, int32_t v) {
    v &= 0x00ffffff;
    if (reg < 0xc0) {
        e->g[reg] = v;
        return;
    }
    switch (reg) {
    case 234: case 235: case 236: case 237: case 238: case 239: case 240: case 241: {
        int k = (reg - 234) ^ 1;
        e->ser[k] = (int16_t)((v >> 8) & 0xffff);
        e->g[reg] = e->ser[k] << 8;
        return;
    }
    case 242: e->machl = esp_sext48((e->machl & ((int64_t)0x00ffffff << 24)) | (int64_t)v); break;
    case 243: e->machl = esp_sext48((e->machl & (int64_t)0x00ffffff) | ((int64_t)v << 24)), e->mac_ovf = 0; break;
    case 244:
        e->memshift = low_ones(v);
        e->memmask = 0x00ffffff & ~(0x00ffffff >> (24 - e->memshift));
        e->memincrement = 1 << e->memshift;
        e->dbase &= e->memmask;
        break;
    case 245: e->dlength = v; break;
    case 246: e->abase = v; break;
    case 247: e->bbase = v; break;
    case 248: e->dbase = v; break;
    case 249: e->sigreg = v, e->mulshift = ((v >> 22) & 1) ? 1 : 2; break;
    case 250: e->ccr = (uint8_t)((v >> 16) & ESP_FLAGS); break;
    case 251: e->cmr = (uint8_t)((v >> 16) & (ESP_FLAGS | ESP_NOT)); break;
    default: return;
    }
    // the copies the program reads
    e->g[242] = e->mac_ovf ? (e->machl < 0 ? 0 : 0x00ffffff) : (int32_t)(e->machl & 0x00ffffff);
    e->g[243] = e->mac_ovf ? (e->machl < 0 ? 0x00800000 : 0x007fffff) : (int32_t)((e->machl >> 24) & 0x00ffffff);
    e->g[244] = (int32_t)((uint32_t)(int32_t)e->dil << 8);
    e->g[245] = e->dlength, e->g[246] = e->abase, e->g[247] = e->bbase, e->g[248] = e->dbase, e->g[249] = e->sigreg;
    e->g[250] = e->ccr << 16, e->g[251] = e->cmr << 16;
}

void esp_load(struct esp *e, const struct esp_image *im, int16_t *dram) {
    memset(e, 0, sizeof *e);
    e->dram = dram;
    for (int i = 0; i < 0xc0; i++) e->g[i] = im->gpr[i];
    e->g[252] = 0x00ffffff, e->g[253] = 0x00800000, e->g[254] = 0x007fffff, e->g[255] = 0;
    e->mulshift = 2;
    esp_write_reg(e, 244, (1 << im->memshift) - 1);
    esp_write_reg(e, 245, im->dlength);
    esp_write_reg(e, 246, im->abase);
    esp_write_reg(e, 247, im->bbase);
    esp_write_reg(e, 248, im->dbase);
    esp_write_reg(e, 249, im->sigreg);
    esp_write_reg(e, 250, im->ccr << 16);
    esp_write_reg(e, 251, im->cmr << 16);
}
