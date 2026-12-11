#!/usr/bin/env python3
# esp2c.py NAME dump.esp > NAME.c
# Converts an ES5510 program (dumped by asr10-cli --esp-dump) into one C function that runs one
# sample frame exactly as the chip does: the instructions written out in order, with the chip's
# pipeline (the multiplier and ALU results land one instruction later, a RAM read two later) laid
# out at conversion time, so only the arithmetic is left to run.
import sys
name, path = sys.argv[1], sys.argv[2]
L = open(path).read().split()
assert L[0] == 'ESP1'
ins = [int(x, 16) for x in L[1:161]]
gpr = [int(x, 16) for x in L[161:161 + 192]]
dl, ab, bb, db, ms, sg, cc, cm, hs = L[353:362]
REG, DELAY, BOTH = 1, 2, 3
OPSEL = [(REG, REG, REG, REG), (REG, REG, REG, DELAY), (REG, REG, REG, BOTH), (REG, REG, DELAY, REG),
         (REG, REG, DELAY, BOTH), (REG, DELAY, REG, REG), (REG, DELAY, DELAY, REG), (REG, BOTH, REG, REG),
         (REG, BOTH, DELAY, REG), (DELAY, REG, REG, REG), (DELAY, REG, REG, DELAY), (DELAY, REG, REG, BOTH),
         (DELAY, REG, DELAY, REG), (DELAY, REG, DELAY, BOTH), (DELAY, BOTH, REG, REG), (DELAY, BOTH, DELAY, REG)]
READ, WRITE, DUMP = 0, 1, 2
A_DELAY, A_TA, A_TB, A_IO = 0, 1, 2, 3
RAMCTL = [(READ, A_DELAY), (WRITE, A_DELAY), (READ, A_TA), (WRITE, A_TA), (READ, A_TB), (DUMP, A_DELAY), (READ, A_IO), (WRITE, A_IO)]
ONE = [0] * 8 + [1] * 7 + [0]
DIL, TRASH = 0x100, 0x101
def target(r): return r if (r < 0xc0 or 234 <= r <= 251) else TRASH

E = next(i for i, x in enumerate(ins) if (x >> 12) & 15 == 15)
N = E + 1
D = []
for x in ins[:N]:
    d = dict(a=(x >> 16) & 0xff, b=(x >> 24) & 0xff, c=(x >> 32) & 0xff, dr=(x >> 40) & 0xff, op=(x >> 12) & 15)
    asrc, adst, msrc, mdst = OPSEL[(x >> 8) & 15]
    d['cyc'], d['acc_t'] = RAMCTL[(x >> 3) & 7]
    d.update(asrc=asrc, adst=adst, msrc=msrc, mdst=mdst, acc=(x >> 6) & 1, skip=(x >> 7) & 1)
    d['c_src'] = d['c'] if msrc == REG else DIL
    d['a_src'] = d['a'] if asrc == REG else DIL
    d['b1_src'] = d['b'] if asrc == REG else DIL
    d['mac_w'] = target(d['c']) if mdst & REG else TRASH
    d['alu_w'] = target(d['a']) if (adst & REG) and d['op'] != 4 else TRASH
    d['upd'] = (not d['skip']) or d['op'] == 4
    D.append(d)
for d in D:  # the delay setup is read once a frame: a program that changes it is not supported
    for w in (d['mac_w'], d['alu_w']):
        assert w != 244, "program writes the memory size"
SETUP = any(245 <= w <= 248 for d in D for w in (d['mac_w'], d['alu_w']))  # it moves its delay or tables
uses_skip = any(d['skip'] for d in D)

o = []
p = o.append
p(f"// {name}: an ASR-10 effect's ES5510 program, converted by esp2c.py from {path.split('/')[-1]}.")
p("// Generated: do not edit.")
p('#include "esp.h"\n')
p(f"const struct esp_image {name}_image = {{")
p("    {" + ", ".join(f"0x{v:06x}" for v in gpr) + "},")
p(f"    0x{dl}, 0x{ab}, 0x{bb}, 0x{db}, 0x{sg}, {ms}, 0x{cc}, 0x{cm},")
p("};\n")
p(f"void {name}_frame(struct esp *e) {{")
p("    int32_t *g = e->g;")
p("    int16_t *dram = e->dram;")
p("    const int ms = e->memshift, mul = e->mulshift;")
cq = "" if SETUP else "const "
p("    const uint32_t amask = (uint32_t)e->memmask >> ms, amem = (uint32_t)e->memmask;")
p(f"    {cq}uint32_t len = ((uint32_t)e->dlength >> ms) + 1, base = (uint32_t)e->dbase >> ms;")
p(f"    {cq}uint32_t abase = (uint32_t)e->abase & amem, bbase = (uint32_t)e->bbase & amem;")
p("    int32_t mc = e->mc, md = e->md, aa = e->aa, ab = e->ab, *ad = e->addr;")
p("    int mw = e->mw, aw = e->aw;")
p("    uint8_t f;")
p("    (void)f; (void)abase; (void)bbase; (void)aa; (void)ab;")

def wr(reg, val, ind):
    if reg == TRASH: return
    if reg < 0xc0: p(f"{ind}g[0x{reg:02x}] = {val} & 0x00ffffff;")
    else:
        p(f"{ind}esp_write_reg(e, {reg}, {val});")
        if 245 <= reg <= 248:  # the program moved its delay or tables
            p(f"{ind}len = ((uint32_t)e->dlength >> ms) + 1, base = (uint32_t)e->dbase >> ms;")
            p(f"{ind}abase = (uint32_t)e->abase & amem, bbase = (uint32_t)e->bbase & amem;")
def dol(val, ind):
    p(f"{ind}{{ int16_t d_ = (int16_t)(({val}) >> 8); if (e->dol_count >= 2) e->dol[0] = e->dol[1], e->dol[1] = d_; else e->dol[e->dol_count++] = d_; }}")
def ram_write(k1, ind):
    d = D[k1]
    if d['cyc'] == READ: return
    if d['cyc'] == WRITE and d['acc_t'] != A_IO: p(f"{ind}dram[ad[{k1}]] = e->dol[0];")
    p(f"{ind}e->dol[0] = e->dol[1]; if (e->dol_count > 0) e->dol_count--;")

for k in range(N):
    d = D[k]; k1 = (k - 1) % N; k2 = (k - 2) % N
    pm, pa = D[k1], D[k1]
    p(f"    // {k:02x}: {ins[k]:012x}")
    # the RAM read issued two instructions ago lands in DIL
    if D[k2]['cyc'] != WRITE:
        if D[k2]['acc_t'] == A_IO: p("    e->dil = 0;")
        else: p(f"    e->dil = dram[ad[{k2}]];")
        p("    g[244] = (int32_t)((uint32_t)(int32_t)e->dil << 8); g[ESP_DIL] = (int32_t)((uint32_t)(uint16_t)e->dil << 8);")
    # this instruction's RAM address
    t = d['acc_t']
    if t == A_DELAY:
        p(f"    {{ uint32_t w = base + ((uint32_t)(g[{k}] & 0x00ffffff) >> ms); if (w >= len) {{ w -= len; if (w >= len) w %= len; }} ad[{k}] = w & amask; }}")
    elif t == A_TA: p(f"    ad[{k}] = ((abase + (uint32_t)g[{k}]) & amem) >> ms;")
    elif t == A_TB: p(f"    ad[{k}] = ((bbase + (uint32_t)g[{k}]) & amem) >> ms;")
    # (I/O: no memory; reads give 0)
    # the previous instruction's multiplier result
    static_m = k > 0 and not D[k1]['skip']
    ind = "        "
    p("    " + ("{" if static_m else "if (mw) {"))
    if not static_m: p(f"{ind}mw = 0;")
    p(f"{ind}int64_t r_ = ((int64_t)esp_sext24(mc) * (int64_t)esp_sext24(md)) << mul;")
    if pm['acc']: p(f"{ind}r_ += e->machl;")
    p(f"{ind}e->mac_ovf = r_ < -((int64_t)1 << 47) || r_ >= ((int64_t)1 << 47);")
    p(f"{ind}e->machl = r_;")
    p(f"{ind}int32_t t_ = e->mac_ovf ? (r_ < 0 ? 0x00800000 : 0x007fffff) : (int32_t)((r_ & 0x0000ffffff000000LL) >> 24);")
    p(f"{ind}g[242] = e->mac_ovf ? (r_ < 0 ? 0 : 0x00ffffff) : (int32_t)(r_ & 0x00ffffff);")
    p(f"{ind}g[243] = t_;")
    wr(pm['mac_w'], "t_", ind)
    if pm['mdst'] & DELAY: dol("t_", ind)
    p("    }")
    p(f"    mc = g[0x{d['c_src']:02x}]; md = g[0x{d['dr']:02x}];")
    # the previous instruction's ALU result
    static_a = k > 0 and not D[k1]['skip']
    if pa['op'] != 0xf:
        p("    " + ("{" if static_a else "if (aw) {"))
        if not static_a: p(f"{ind}aw = 0;")
        p(f"{ind}f = e->ccr;")
        p(f"{ind}int32_t s_ = esp_alu({pa['op']}, aa, ab, &f);")
        if pa["alu_w"] == TRASH and not (pa["op"] != 4 and (pa["adst"] & DELAY)): p(f"{ind}(void)s_;")
        wr(pa["alu_w"], "s_", ind)
        if pa['op'] != 4 and (pa['adst'] & DELAY): dol("s_", ind)
        if pa['upd']: p(f"{ind}e->ccr = f; g[250] = f << 16;")
        p("    }")
    elif not static_a:
        p("    aw = 0;")
    # the skip test, with the flags the previous instruction left
    if d['skip']:
        p("    { int c_ = (e->ccr & e->cmr & ESP_FLAGS) != 0; if (e->cmr & ESP_NOT) c_ = !c_;")
        p(f"      mw = !c_; aw = !c_{' || 1' if d['op'] == 4 else ''}; }}")
    if k == N - 1:  # END
        if not d['skip']: p("    mw = 1; aw = 1;")
        p("    e->dbase -= e->memincrement; if (e->dbase < 0) e->dbase = e->dlength; g[248] = e->dbase;")
        ram_write(k1, "    ")
        break
    if ONE[d['op']]: p(f"    ab = g[0x{d['b1_src']:02x}];")
    else: p(f"    aa = g[0x{d['a_src']:02x}]; ab = g[0x{d['b']:02x}];")
    ram_write(k1, "    ")
p("    e->mc = mc, e->md = md, e->aa = aa, e->ab = ab, e->mw = mw, e->aw = aw;")
p("}")
print("\n".join(o))
