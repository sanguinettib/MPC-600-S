# varstops.py ROM outdir: each variation's value at every stop (vars_ROM.json: [var][stop] = text).
import sys, json, os
sys.path.insert(0, os.path.dirname(__file__))
from emu import *
rom, od = int(sys.argv[1]), sys.argv[2]
stops = json.load(open(f"{od}/st{rom}.json"))['stops']
def value(line, sub, nsub):
    if nsub > line.count('=') or line.startswith('<'):
        rest = line.split('=', 1)[1] if '=' in line else line.split('>', 1)[-1]
        t = rest.split()
        return t[sub] if sub < len(t) else None
    parts = line.split('=')
    if sub + 1 >= len(parts): return None
    v = parts[sub + 1]
    return v.split()[0] if sub + 2 < len(parts) and v.split() else v.strip()
out = []
for v in range(4):
    r = Run(); r.select(rom)
    for i in range(v): r.press(UP, 0.6)
    r.t += 1.0
    for p in range(len(stops)): r.press(RIGHT, 0.4); r.mark(p)
    ev = events(r.go())
    row = []
    for p, (t, _) in enumerate(r.marks):
        line = shown_at(ev, t - 0.02)
        nsub = sum(1 for x in stops if x['line'] == stops[p]['line'])
        row.append(value(line, stops[p]['sub'], nsub))
    out.append(row)
json.dump(out, open(f"{od}/vars_{rom}.json", "w"))
print(rom, [r[:4] for r in out])
