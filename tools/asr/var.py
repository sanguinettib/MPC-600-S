# For each variation of an effect: select it, then read every field's value from the display.
import subprocess, sys, os, re
rom, nvar, pages, out = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
D = os.path.dirname(os.path.abspath(__file__))
ROMS = os.environ.get("ASR_ROMS", os.path.expanduser("~/asr10-port/src/asr10emu/roms"))  # the ROMs: never in this repo
ev = []
def b(t, c): ev.extend(["--button", f"{t:.3f}:{c}:1", "--button", f"{t+0.04:.3f}:{c}:0"])
t = 16.0; b(t, 7)
for i in range(rom): t += 0.25; b(t, 10)
t += 1.5; b(t, 5); t += 0.5; b(t, 9); t += 1.0
for v in range(nvar):
    if v: b(t, 10); t += 0.6        # next variation
    for p in range(pages): b(t, 17); t += 0.4   # all the way round, back to VAR
    t += 0.4
cmd = [os.path.expanduser("~/asr10-port/src/asr10emu/asr10-cli"), "--roms", ROMS, "--disk", ROMS + "/os353.img", "--seconds", f"{t+1:.2f}"] + ev
p = subprocess.run(cmd, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True, errors="replace")
open(out, "w").write(p.stderr)
