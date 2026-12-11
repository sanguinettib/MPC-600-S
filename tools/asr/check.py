# check.py ROM...: does setting each control from its own table give each variation's registers?
# (the controls independent: a register set by one control only). Prints what does not.
import sys, json, os
sys.path.insert(0, os.path.dirname(__file__))
from emu import read_dump
OD = os.environ.get("ASR_DATA", ".")
SKIP = ("MOD SRC", "DST", "MIN", "MAX", "MOD=", "MIXMOD")

def skipped(line):
    lab = line.split('=')[0]
    return any(k in lab for k in SKIP)

def load(rom):
    st = json.load(open(f"{OD}/st{rom}.json"))
    sw = []
    for i, s in enumerate(st['stops']):
        d = json.load(open(f"{OD}/sw_{rom}_{i+1}.json"))
        d['skip'] = skipped(s['line'])
        sw.append(d)
    vars_ = json.load(open(f"{OD}/vars_{rom}.json"))
    imgs = [read_dump(f"{OD}/img_{rom}_{v}.esp")[1] for v in range(4)]
    return st, sw, vars_, imgs

def check(rom):
    st, sw, vars_, imgs = load(rom)
    owner = {}
    for i, d in enumerate(sw):
        if d['skip']: continue
        for r in d['regs']: owner.setdefault(r, []).append(i)
    shared = {r: o for r, o in owner.items() if len(o) > 1}
    bad = []
    for v in range(4):
        g = list(imgs[0])
        for i, d in enumerate(sw):
            if d['skip']: continue
            val = vars_[v][i]
            if val in d['vals']:
                row = d['tab'][d['vals'].index(val)]
                for r, x in zip(d['regs'], row):
                    if r < 0xc0: g[r] = x
            elif val != vars_[0][i]:
                bad.append((v, i + 1, st['stops'][i]['line'], 'value not swept', val))
        diff = [r for r in range(0xc0) if g[r] != imgs[v][r]]
        if diff: bad.append((v, 'regs', [(hex(r), hex(g[r]), hex(imgs[v][r])) for r in diff][:8]))
    return shared, bad

if __name__ == "__main__":
    for rom in map(int, sys.argv[1:]):
        shared, bad = check(rom)
        print(rom, 'shared', {hex(r): o for r, o in shared.items()}, 'bad', len(bad))
        for b in bad[:6]: print('  ', b)
