# sweepall.py ROM STOP N STEP outdir: the cursor on stop STOP (1 = the first field after VAR), the
# value down N times then up N times; for every value shown on the way up, the registers as the OS
# left them (only those it wrote in the sweep), and how many program words it rewrote.
import sys, json, os, re
sys.path.insert(0, os.path.dirname(__file__))
from emu import *
rom, stop, n, step, od = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), float(sys.argv[4]), sys.argv[5]
st = json.load(open(f"{od}/st{rom}.json"))['stops'][stop - 1]
_all = json.load(open(f"{od}/st{rom}.json"))['stops']
nsub = sum(1 for x in _all if x['line'] == st['line'])  # the stops on this line
def sweep(n):
  global r
  r = Run(); r.select(rom)
  for i in range(stop): r.press(RIGHT, 0.4)
  r.t += 0.3; r.mark('down')
  for i in range(n): r.press(DOWN, step)
  r.t += 1.0; r.mark('up')
  for i in range(n): r.press(UP, step)
  r.t += 0.5; r.mark('end')
  ev = events(r.go(hostlog=True))
  t_down, t_up = r.marks[0][0], r.marks[1][0]

  def value(line, sub):  # the stop's value in the line
      if nsub > line.count('=') or line.startswith('<'):  # values side by side after one label
          rest = line.split('=', 1)[1] if '=' in line else line.split('>', 1)[-1]
          t = rest.split()
          return t[sub] if sub < len(t) else None
      parts = line.split('=')
      if sub + 1 >= len(parts): return None
      v = parts[sub + 1]
      return v.split()[0] if sub + 2 < len(parts) and v.split() else v.strip()

  _, gpr, _ = read_dump(f"{od}/img_{rom}_0.esp")
  state = list(gpr) + [0] * 64  # 0xC0-0xFF: the special registers as written
  # settled display lines: shown for 40 ms or more
  D = [i for i, e in enumerate(ev) if e[0] == 'd']
  settled = set(i for k, i in enumerate(D) if (ev[D[k + 1]][1] if k + 1 < len(D) else 1e9) - ev[i][1] >= 0.04)
  seq, ni, written, tnow, started, bottom = [], 0, set(), 0, False, None
  for i, e in enumerate(ev):
      if e[0] == 'd':
          tnow = e[1]
          if tnow >= t_down - 0.05: started = True
      elif e[0] == 'g':
          state[e[1]] = e[2]
          if started: written.add(e[1])
      elif e[0] == 'i' and started: ni += 1
      if e[0] == 'd' and i in settled and started:
          v = value(e[2], st['sub'])
          if v is None: continue
          if tnow < t_up - 0.05: bottom = (v, dict(enumerate(state)))  # the last on the way down
          else: seq.append((v, dict(enumerate(state))))
  if bottom: seq.insert(0, bottom)
  return seq, written, ni
while True:
  seq, written, ni = sweep(n)
  vals = []
  for v, s in seq:
    if not vals or vals[-1] != v: vals.append(v)
  if len(vals) <= n or n >= 4800: break
  n *= 3
# the registers it moves: those the OS wrote whose value is not the same at every value (the OS
# rewrites some all the time, as modulation)
regs = sorted(r for r in written if len({x[1][r] for x in seq}) > 1)
if len({v for v, _ in seq}) <= 1: regs = sorted(written)  # one value seen (a two-way choice): what it wrote
vals, tab = [], []
for v, s in seq:
    row = [s[r] for r in regs]
    if vals and vals[-1] == v: tab[-1] = row; continue
    vals.append(v); tab.append(row)
# the up phase may start a step above the bottom: keep from its lowest point on
json.dump({'rom': rom, 'stop': stop, 'line': st['line'], 'sub': st['sub'], 'regs': regs, 'vals': vals, 'tab': tab, 'ninstr': ni},
          open(f"{od}/sw_{rom}_{stop}.json", "w"))
print(rom, stop, st['line'], st['sub'], 'n', len(vals), vals[:3], vals[-3:], 'regs', [hex(x) for x in regs], 'ni', ni)
