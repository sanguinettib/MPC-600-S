# Parse a sweep log: for every settled display line, the ESP writes made just before it.
import re, sys, json, collections
log = sys.argv[1]
ev = []   # ('d', t, text) or ('w', kind, reg, val)
for l in open(log, errors='replace'):
    m = re.match(r'^\[ *([0-9.]+)s\] \|(.*)\|\s*$', l)
    if m: ev.append(('d', float(m.group(1)), m.group(2).rstrip())); continue
    m = re.match(r'ESPHOST gpr ([0-9a-f]+) <- ([0-9a-f]+)', l)
    if m: ev.append(('w', 'g', int(m.group(1), 16), int(m.group(2), 16))); continue
    m = re.match(r'ESPHOST (instr|both) ([0-9a-f]+) <- ([0-9a-f]+)', l)
    if m: ev.append(('w', 'i', int(m.group(2), 16), int(m.group(3), 16)))
ds = [i for i, e in enumerate(ev) if e[0] == 'd']
settled = set()
for k, i in enumerate(ds):
    nt = ev[ds[k+1]][1] if k + 1 < len(ds) else ev[i][1] + 1
    if nt - ev[i][1] >= 0.04: settled.add(i)
res = []; pend = collections.OrderedDict(); ninstr = 0
for i, e in enumerate(ev):
    if e[0] == 'w':
        if e[1] == 'i': ninstr += 1
        else: pend[e[2]] = e[3]
    elif i in settled:
        if not res or res[-1]['text'] != e[2] or pend:
            res.append({'t': e[1], 'text': e[2], 'w': dict(pend), 'ni': ninstr})
        pend = collections.OrderedDict(); ninstr = 0
json.dump(res, open(log.replace('.log', '.json'), 'w'))
if len(sys.argv) > 2:
    for r in res: print(f"{r['t']:7.2f} {r['text']:<24} i{r['ni']:<3} " + ' '.join(f"{k:02x}={v:06x}" for k, v in r['w'].items()))
