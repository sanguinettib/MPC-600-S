# images.py ROM outdir: each variation's ESP program and registers as the ASR-10 leaves them
# (img_ROM_V.esp), and the registers the OS writes while nothing is touched (idle_ROM.json).
import sys, json, os
sys.path.insert(0, os.path.dirname(__file__))
from emu import *
rom, od = int(sys.argv[1]), sys.argv[2]
for v in range(4):
    r = Run(); r.select(rom)
    for i in range(v): r.press(UP, 0.6)
    r.t += 1.0
    r.go(dump=f"{od}/img_{rom}_{v}.esp")
r = Run(); r.select(rom); r.t += 1.0; r.mark('idle'); r.t += 4.0
ev = events(r.go(hostlog=True))
# the times: the display lines' times are the only clock in the log, so idle writes are those
# after the last display change
last = max(i for i, e in enumerate(ev) if e[0] == 'd')
idle = sorted({e[1] for e in ev[last + 1:] if e[0] == 'g'})
json.dump(idle, open(f"{od}/idle_{rom}.json", "w"))
print(rom, "idle regs", [hex(x) for x in idle])
