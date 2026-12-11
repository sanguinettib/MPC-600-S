import json, re, collections
res = json.load(open('hall.json'))
def val(s):
    s = s.strip(); m = re.match(r'[+-]?\d+', s); return int(m.group()) if m else None
groups = collections.OrderedDict()
for r in res:
    t = r['text'].strip()
    if '=' not in t or t.startswith('FX=') or t.startswith('FREE'): continue
    lab, v = t.split('=', 1)
    groups.setdefault(lab, []).append((v, r['w']))
tabs = {}
def up_phase(entries, key):
    vals = [key(v) for v, w in entries]
    i = min(range(len(vals)), key=lambda k: (vals[k], -k))  # last time at the minimum
    return entries[i:]
for lab, ents in groups.items():
    if lab in ('VAR', 'BUS1 MIXMOD'): continue
    if lab == 'DETUNE RATE':
        rate = [(v, w) for v, w in ents if 0x6a in map(int, w)] ; amt = [(v, w) for v, w in ents if 0x68 in map(int, w)]
        # rate value before ' AMT=', amount after
        for name, es, f in (('DETUNE RATE', rate, lambda v: int(v.split()[0])), ('DETUNE AMT', amt, lambda v: int(v.split('=')[1]))):
            d = {}
            for v, w in up_phase(es, f): d[f(v)] = w
            tabs[name] = d
        continue
    d = {}
    for v, w in up_phase(ents, val): 
        if w: d[val(v)] = w
    tabs[lab] = d
for k, d in tabs.items():
    ks = sorted(d); regs = collections.Counter(r for w in d.values() for r in w)
    print(f"{k:22} {ks[0]}..{ks[-1]} n={len(ks)} missing={[x for x in range(ks[0], ks[-1]+1) if x not in d][:8]} regs={[hex(int(r)) for r in regs]}")
json.dump({k: {str(v): {str(r): x for r, x in w.items()} for v, w in d.items()} for k, d in tabs.items()}, open('hall_tabs.json', 'w'))
