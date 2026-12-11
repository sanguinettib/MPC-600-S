# Shared helpers: drive the ASR-10 emulator (asr10-port's CLI) and read what it showed and wrote.
import subprocess, os, re
ROMS = os.environ.get("ASR_ROMS", os.path.expanduser("~/asr10-port/src/asr10emu/roms"))  # the ROMs: never in this repo
CLI = os.environ.get("ASR_CLI", os.path.expanduser("~/asr10-port/src/asr10emu/asr10-cli"))
UP, DOWN, RIGHT = 10, 11, 17

class Run:
    def __init__(self):
        self.ev, self.t, self.marks = [], 16.0, []
    def press(self, code, gap):
        self.ev += ["--button", f"{self.t:.3f}:{code}:1", "--button", f"{self.t+0.04:.3f}:{code}:0"]
        self.t += gap
    def select(self, rom):  # ROM-rom (ROM-01 is rom 1): the effect, then its VAR page
        self.press(7, 0.25)
        for i in range(rom + 1): self.press(UP, 0.25)
        self.t += 1.25; self.press(5, 0.5); self.press(9, 1.0)
    def mark(self, what):
        self.marks.append((self.t, what))
    def go(self, log=None, dump=None, hostlog=False):
        cmd = [CLI, "--roms", ROMS, "--disk", ROMS + "/os353.img", "--seconds", f"{self.t+1:.2f}"] + self.ev
        if dump: cmd += ["--esp-dump", dump]
        env = dict(os.environ, ESP_HOSTLOG="1") if hostlog else None
        p = subprocess.run(cmd, env=env, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True, errors="replace")
        if log: open(log, "w").write(p.stderr)
        return p.stderr

def events(text):  # ('d', t, line) the display; ('g', reg, val) a GPR write; ('i', addr, val) an instruction write
    ev = []
    for l in text.splitlines():
        m = re.match(r'^\[ *([0-9.]+)s\] \|(.*)\|\s*$', l)
        if m: ev.append(('d', float(m.group(1)), m.group(2).rstrip())); continue
        m = re.match(r'ESPHOST gpr ([0-9a-f]+) <- ([0-9a-f]+)', l)
        if m: ev.append(('g', int(m.group(1), 16), int(m.group(2), 16))); continue
        m = re.match(r'ESPHOST (instr|both) ([0-9a-f]+) <- ([0-9a-f]+)', l)
        if m: ev.append(('i', int(m.group(2), 16), int(m.group(3), 16)))
    return ev

def shown_at(ev, t):  # the line on the display at time t
    last = ''
    for e in ev:
        if e[0] == 'd':
            if e[1] > t: break
            last = e[2]
    return last

def read_dump(path):
    L = open(path).read().split()
    assert L[0] == 'ESP1'
    return [int(x, 16) for x in L[1:161]], [int(x, 16) for x in L[161:161 + 192]], L[353:362]
