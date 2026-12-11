# Sweep one ASR effect's parameters in the emulator, recording the ESP writes each value makes.
# usage: sweep.py ROMNUM PAGES DOWN UP out.json   (PAGES: how many right-arrow fields after VAR)
import subprocess, sys, re, json, os
STEP = float(os.environ.get("STEP", "0.09"))
rom, pages, down, up, out = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), sys.argv[5]
D = os.path.dirname(os.path.abspath(__file__))
ROMS = os.environ.get("ASR_ROMS", os.path.expanduser("~/asr10-port/src/asr10emu/roms"))  # the ROMs: never in this repo
ev = []
def b(t, c): ev.extend(["--button", f"{t:.3f}:{c}:1", "--button", f"{t+0.04:.3f}:{c}:0"])
t = 16.0; b(t, 7)
for i in range(rom): t += 0.25; b(t, 10)
t += 1.5; b(t, 5); t += 0.5; b(t, 9); t += 1.0
marks = []
for p in range(pages + 1):
    if p: b(t, 17); t += 0.4
    marks.append(("page", p, t))
    for i in range(down): b(t, 11); t += STEP
    t += 0.3
    marks.append(("sweep", p, t))
    for i in range(up): b(t, 10); t += STEP
    t += 0.3
    # back to the start value is not needed: each param keeps its last value (max)
env = dict(os.environ, ESP_HOSTLOG="1")
cmd = [os.path.expanduser("~/asr10-port/src/asr10emu/asr10-cli"), "--roms", ROMS, "--disk", ROMS + "/os353.img",
       "--seconds", f"{t+1:.2f}", "--esp-dump", out + ".esp"] + ev
p = subprocess.run(cmd, env=env, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True, errors="replace")
open(out + ".log", "w").write(p.stderr)
