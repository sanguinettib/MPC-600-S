# stops.py ROM out.json: the effect's fields as the cursor stops on them (right arrow from VAR),
# each line's values split into their own stops; and its variations' names.
import sys, json, re
sys.path.insert(0, __import__('os').path.dirname(__file__))
from emu import *
rom, out = int(sys.argv[1]), sys.argv[2]
r = Run(); r.select(rom)
r.mark('var0')
for v in range(8): r.press(UP, 0.5); r.mark(f'var{v+1}')
for v in range(8): r.press(DOWN, 0.3)
r.t += 0.5; r.mark('start')
for p in range(48): r.press(RIGHT, 0.4); r.mark(f'stop{p+1}')
ev = events(r.go())
name = ''
for e in ev:
    if e[0] == 'd' and e[2].startswith('FX=ROM'): name = e[2][10:].strip()
vars = []
for t, w in r.marks:
    if w.startswith('var'):
        s = shown_at(ev, t - 0.02)
        if s.startswith('VAR=') and s not in vars: vars.append(s)
lines = [shown_at(ev, t - 0.02) for t, w in r.marks if w.startswith('stop')]
stops, prev = [], None
for l in lines:
    if l.startswith('VAR='): break
    sub = stops[-1]['sub'] + 1 if prev == l else 0
    stops.append({'line': l, 'sub': sub}); prev = l
json.dump({'rom': rom, 'name': name, 'vars': [v[4:].strip() for v in vars], 'stops': stops}, open(out, 'w'), indent=1)
print(rom, name, len(vars), len(stops))
