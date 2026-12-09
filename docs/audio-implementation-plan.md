# Implementation plan: machine rate, clock emulation, conversion and bit depth

Implements `audio-architecture.md` (section numbers below refer to it). Personal build, firmware 1.3.

## Principles

- **STANDARD at 44.1 kHz stays bit-for-bit as it is** until a stage says otherwise. The existing host
  suite (`make test`, `os/test.c`, about 200 rate-dependent checks) is the guard and must pass after
  every stage.
- **Each stage ends in something usable on the device**, not a half-built layer.
- **Hardware questions are answered before code depends on them.** Only stage 0 needs the device in
  advance; stages 1–3 carry no hardware risk.
- New behaviour is off by default and reached through one settings page.

## Order at a glance

| Stage | Result | Needs the device first | Size |
|---|---|---|---|
| 0 | Probe: which rates, periods and filters really work | It is the device test | Small |
| 1 | Clocked reader at 44.1 kHz (EMULATION, no rate change) | No | Medium |
| 2 | Engine rate as a start-up variable; all 44100 constants gone | No | Large, mechanical |
| 3 | One conversion module replaces the ad-hoc converters | No | Medium |
| 4 | Converter stage and profiles: MACHINE HELD, then NATIVE and 48 kHz | Stage 0 for NATIVE / 48 kHz | Medium |
| 5 | Sampler front end and bit depth | No | Large |
| 6 | Load conversion, project profile, Convert page | No | Small |
| 7 | Deferred items, each on demand | Varies | n/a |

Stage 0 can run at any time and in parallel with stage 1. Stage 1 comes first in code because it
delivers most of the audible improvement with no dependency on anything else.

---

## Stage 0: hardware probe

**Status: done 2026-12-09.** Results are in the architecture, section 2.2. 22.05, 32, 44.1 and 48 kHz
work; 24 kHz does not open; periods from 32 frames; 2 GB of memory; no I2C access. Not measured:
DAC image leakage (needs a second recorder at a higher rate).

**Goal:** replace every "should work" in the architecture (section 10) with a measurement.

**Work**

1. Extend `os/probe/` with a small static program, `rate-probe`, run by `mpc-probe`:
   - For playback and capture: ask the card for its allowed rate, period and buffer ranges
     (`SNDRV_PCM_IOCTL_HW_REFINE`) and print them.
   - Try to open both streams together at 22.05, 24, 32, 44.1 and 48 kHz with periods 32, 64, 128
     and 256; print which succeed and the settings obtained.
   - Print the clock tree lines for the I2S master clock at each rate
     (`/sys/kernel/debug/clk/clk_summary`, if readable).
   - Print memory (`/proc/meminfo`) and whether `/dev/i2c-2` exists.
2. Add a loop-back mode (cable from line out to line in), writing results to the card:
   - a 1 kHz tone at each rate: measured frequency (true rate), level, noise floor;
   - a sine sweep at each rate for each of the four DAC and ADC filter settings: frequency response
     and round-trip delay in samples;
   - at 22.05 kHz, the spectrum from 11 to 20 kHz while playing a 5 kHz tone (image leakage).
3. Optional, only if wanted: write the super slow filter bit by raw I2C and repeat one sweep; restore
   the register afterwards. Skipped by default (it bypasses the driver).
4. The probe reads the filter controls at start and puts them back at the end.

No attempt is made at 88.2 or 96 kHz: the master clock would exceed the codec's maximum.

**Files:** `os/probe/rate_probe.c` (new), `os/probe/mpc-probe`, `os/Makefile` (package it as the
existing `mpc-probe.zip`).

**Done when:** one `probe.txt` from the device answers: which rates open; smallest usable period at
each; true rate error; response and delay of each filter; free memory.

**Decisions it feeds:** whether NATIVE and 48 kHz exist (stage 4); the period table; the latency
table; the maximum take length (stage 5).

---

## Stage 1: the clocked reader (EMULATION at 44.1 kHz)

**Status: first part done 2026-12-09** (branch `vintage-audio`). In: `os/reader.c`, `os/reader.h`
(band-limited step, 32 taps, 128 interpolated phases), the VARIABLE and FIXED clocks in
`render_voice`, the shared fixed clock, the drain at a sound's end, a global Reader and Clock
setting on Additional Settings 4, host tests (fold-back from about -30 dBc to under -110 dBc).
Still to do: the machine model per program (items 4, 5: for now one global setting), the latency
alignment of native voices and the click (item 3: clocked notes are 16 samples late), the
reconstruction filter, and the device benchmark that sets the pitch cap (now 8 edges a sample).
The test "output equals input at root pitch" was wrong: a held DAC has its droop, by design.

**Goal:** remove the fold-back tones. Architecture section 5.

**Work**

1. `os/reader.c`, `os/reader.h` (new):
   - the band-limited step table (integral of a Kaiser-windowed sinc; 32 taps, passband to 18 kHz at
     44.1 kHz; 64 phases), built once at start;
   - per-voice state: held value, pending-correction ring one kernel long, clock phase;
   - `reader_variable()` and `reader_fixed()`, each filling a block from a sound, a pitch ratio and
     start / end / loop / reverse, using the same fetch-order logic `render_voice` has today;
   - the shared fixed clock: one phase in `struct engine`, advanced once per block.
2. `os/engine.c`: `render_voice` calls the reader chosen by the voice's program in place of
   `s->data[i0]`. Add a drain state after `V_RELEASE` / end of sound so pending corrections play out;
   a stolen voice emits a final step to zero. Native reader path untouched.
3. Latency alignment: in EMULATION, native-reader voices, synth voices and the click are delayed by
   half a kernel (a short delay line on their path); `rec->latency` gains the same amount.
4. Machine model per program (section 5.3): three fields (clock, fixed rate, reconstruction filter)
   added to the program structure; saved and loaded with programs, absent fields meaning "native".
   Find the program save/load code in `os/disk.c` and extend its format compatibly.
5. UI: a "Machine" line on the program page with the presets and the three fields; a global
   "Reader: NATIVE / CLOCKED" on the settings page, default NATIVE. Help text in `os/help.c`.
6. Pitch cap for the variable clock, set from the benchmark below.

**Tests (host)**

- Sine at Fs/Fe ratios 29760/44100, 40000/44100, 26040/44100 and pitches -12, 0, +7, +12: every
  component that is not the tone or one of its true images below Fe/2 is under -70 dBc.
- Sound at Fe, root pitch, variable clock: output equals input delayed by half a kernel, within 1e-4.
- Fixed clock, two voices started at different block offsets: outputs are sample-identical after
  alignment (shared clock).
- Voice end, steal, loop, reverse: no discontinuity above the kernel's own ripple; drain reaches zero.
- Native reader: existing tests unchanged.

**Device check:** a benchmark screen or log line: 32 clocked voices, stereo, at +12 and +24
semitones; CPU from the existing meter. Sets the pitch cap and confirms the kernel length.

**Done when:** with Reader = CLOCKED, a 29.76 kHz sound played at root pitch shows no tones at 11.3
and 17.3 kHz, and STANDARD with Reader = NATIVE is bit-identical to before.

---

## Stage 2: engine rate as a start-up variable

**Goal:** no source line assumes 44100. Architecture section 9. No audible change at 44.1 kHz.

**Work**

1. `engine_rate` (an `int`, set once before audio starts; `ENGINE_RATE` removed so the compiler
   finds every use). A second value, `codec_rate`, equal to it for now.
2. Sweep, file by file, converting frame counts to times:
   - `os/engine.c`, `os/eq.c`, `os/master.c` (its own `SR`): coefficients, click (`CLICK_FRAMES`),
     fades (`FADE_FRAMES`);
   - `os/fx.c` (`SR`, `DLY_MAX`, `CB`, comb and all-pass tables, the literal at line 1132): buffers
     allocated at start from the rate, tunings scaled by Fe / 44100;
   - `os/seq.c` (ticks per frame); `os/recorder.h` / `recorder.c` (`REC_CHUNK`, `REC_PREROLL`,
     clamps); `os/record.c` (rate list capped at Fe, memory estimate, durations);
   - `os/zones.c`, `os/onset.c` (windows); `os/disk.c` (bounce and export), `os/xl.c`,
     `os/mpcsave.c`, `os/xpm.c`, `os/fxpage.c`, `os/os.c`;
   - `os/alsa_out.c` (`RATE`, start-up hold and fade, `USB_FILL`, period list gains 64).
3. Built-in sounds generated for Fe: the S600 waves (`tools/s600_waves.py` output is 44.1 kHz data;
   convert once at start with the stage 3 module, or with the existing recorder kernel until then)
   and the click.
4. Insert-effect cost weights: keep today's at 44.1 kHz; scale by Fe / 44100 elsewhere until measured.
5. A hidden preference `engine_rate` (not yet on a settings page) so the device can be started at
   22.05, 24, 32 or 48 kHz for testing once stage 0 says which open.

**Tests (host)**

- Whole existing suite at 44.1 kHz: unchanged results.
- The engine built at 24000 and 48000 in the same test binary: a tone through each effect has the
  same pitch, delay time and decay time (within tolerance) as at 44.1 kHz; the sequencer plays a bar
  in the same wall time; the click has the same length in milliseconds.
- `grep -n 44100 os/` returns only file-format defaults (`snd.c`) and the stems model's rate.

**Done when:** the device runs at another rate from the hidden preference with correct tempo, effect
times and tuning.

---

## Stage 3: one conversion module

**Goal:** every rate conversion goes through the same, good code. Architecture section 7.

**Work**

1. `os/src.c`, `os/src.h` (new):
   - OFFLINE: Kaiser-windowed sinc, about 64 zero crossings a side, tabulated; cutoff set from the
     lower of the two rates; streaming interface (push input, pull output) plus a whole-buffer helper;
   - REALTIME: 16 taps, for the USB ring readers and file preview.
2. Replace, one call site at a time, each with a test that pins the new result:
   `recorder.c` (`make_sound`, `rec_stream_*`), `rec_convert_44k` (kept as "as it sounds", now by
   rendering through the native reader; "clean" added), `xpm.c` layer mix, `xl.c`, `mpcsave.c`,
   `fxpage.c` effect print, `os.c` Convert, `record.c` zone conversion, stems in and out.
3. `alsa_out.c`: the USB drift readers use REALTIME (same behaviour at ratio 1).

**Tests (host):** 1 kHz and 19 kHz tones 44.1 to 48 kHz and back: level within 0.01 dB, all spurs
under -100 dBc; streaming output equals whole-buffer output bit for bit; Live Looper IMMEDIATE equals
AFTER 1ST LOOP bit for bit (the existing guarantee, re-pinned); impulse position preserved.

**Done when:** no interpolation loop remains outside `src.c` and `reader.c`.

---

## Stage 4: converter stage and profiles

**Goal:** MACHINE exists. Architecture sections 4 and 9.

**Work**

1. `os/alsa_out.c`:
   - open the card at `codec_rate` = N × `engine_rate`; period = N × engine block;
   - output: each engine frame written N times (HELD) or once (NATIVE);
   - input: with N > 1, filter then keep every Nth frame. Filter OFF and CLEAN (half-band FIR) in
     this stage; ANALOG arrives with stage 5;
   - USB audio taps after the hold; enabled only when `codec_rate` is 44.1 kHz, and the settings page
     says so otherwise.
2. Codec filter controls: find `Playback Digital Filter` and `Capture Digital Filter` next to the
   existing `Playback Volume` lookup; read at start, set for the profile, restore on every exit path
   (including the start script's fallback in `tools/make_autorun.py`).
3. Latency: computed from period, N, the filter's delay from the stage 0 measurements, and the
   reader's half kernel; replaces `period * 3 + 40`.
4. Settings page: "Machine" with the profiles of section 4 that stage 0 found usable. Changing it
   asks to save, writes the preference and restarts the program (re-exec through the start script).
5. Order of delivery inside the stage:
   - first MACHINE HELD at 22.05 kHz (codec at 44.1 kHz: no hardware dependency);
   - then HELD at 24 kHz, NATIVE at 22.05 / 24 / 32 kHz and EMULATION at 48 kHz, as stage 0 allows.

**Tests (host):** hold and reduce against a simulated card: a sine at Fe comes out of the hold with
images at the expected frequencies and levels (sinc law); input reduce with OFF folds a 15 kHz tone
to the predicted frequency; with CLEAN it is under -80 dB; latency formula against the simulated
chain.

**Device check:** loop-back per profile: true pitch, latency compensation (a recorded click lands on
the grid), CPU meter, no clicks when entering or leaving; stock app sounds the same after exit.

**Done when:** the device boots into MACHINE 22 (HELD), plays, records and returns to STANDARD.

---

## Stage 5: sampler front end and bit depth

**Goal:** one path for recording and conversion, one quantisation per sound. Sections 6 and 8.

**Work**

1. Capture in float: `recorder.c` chunks become `float`; threshold, pre-roll and peak code follow;
   the maximum take length is recomputed from memory and shown.
2. `os/frontend.c`, `os/frontend.h` (new): the streaming core (filter, sample at Fs via `src`, level,
   quantise) reading the recorder's chunks directly. `recorder_take`, `rec_convert` and
   `rec_stream_*` become thin wrappers; the whole-take copy disappears.
3. Input filters: OFF, CLEAN, ANALOG (4- and 6-pole Butterworth, 2× internal oversampling when the
   cutoff is above a fifth of the input rate). ANALOG also becomes available to the converter stage's
   input (stage 4).
4. Quantiser: level mode OFF / BEFORE BITS / AFTER BITS; ADC noise switch (position-seeded Gaussian,
   0.4 step); triangular dither for 16 bits from a finer source; Bits gains FULL.
5. `bits` in `struct sample`; set by the quantiser; cleared by every operation that changes values
   (list them from the callers of `replace_sample`); saved and loaded (a small chunk in WAV files, a
   spare header field in `.snd` if one is free, else inferred as 16).
6. Export: `wav.c` 16-bit scale changed to 32768 with clamping; dither rule of section 8 in `wav.c`,
   `snd.c`, `mpcsave.c`, `xl.c`.
7. UI: the record and Convert Sample pages gain Filter (OFF / CLEAN / ANALOG, replacing the
   anti-alias switch) and Level (replacing Normalize); ADC noise and the defaults go on the settings
   page beside the existing recording defaults (`os/prefs.c`). Old preference values map onto the
   new ones (anti-alias ON = CLEAN, Normalize ON = BEFORE BITS).

**Tests (host):** streaming equals batch bit for bit, with and without noise; ANALOG filter response
against the analog prototype at several rates; quantiser: step size, clipping, noise statistics, grid
membership for each bit depth; `bits` survives save and load in each format and is cleared by each
edit; a 12-bit sound exported to 16-bit WAV and reloaded is identical; a FULL sound exported to
16-bit carries dither of the right level.

**Done when:** a take recorded in each profile matches the offline conversion of the same input, and
the old settings produce the old results within the tolerance of the better kernel.

---

## Stage 6: load conversion and project profile

**Goal:** sounds and projects behave sensibly across profiles. Section 7.

**Work**

1. Preference *Load conversion* (AS IS / CONVERT), default per profile; applied in the common load
   path (`disk.c`, `xpm.c`, `xl.c`, `os.c` file load) through `src` OFFLINE; start, end and loop
   points scaled.
2. Projects record the profile; loading under another one shows a notice with the conversion choice.
3. "Convert to engine rate" with *as it sounds* / *clean*.
4. Manual: a chapter on profiles, the reader, recording filters and bit depth
   (`docs/manual/manual.html`).

**Tests (host):** load a 44.1 kHz program under MACHINE 22 with CONVERT: lengths, loop points and
pitch correct; the files on disk untouched; saving then loading under STANDARD plays at the same
pitch.

---

## Stage 7: deferred, each only if wanted

| Item | Trigger |
|---|---|
| Voice stage at 2 × Fe inside the engine | Voice filter or drive aliasing is audible in EMULATION |
| USB audio at codec rates other than 44.1 kHz | Needed in MACHINE 24 / 32 or EMULATION 48 |
| Super slow DAC filter by raw I2C | Stage 0 shows it works and NATIVE sounds too smooth |
| Reconstruction filter that tracks the clock; elliptic input filter | Wanting a specific machine's response |
| Per-voice output word, on the held values | Wanting coarse-DAC decays |
| Companded 8-bit sounds | Wanting that early-sampler sound |
| CLEAN reader (no hold) | Wanting hi-fi programs beside vintage ones |

## Open points to confirm while implementing

- Where exactly program parameters are serialized, and whether the format tolerates new fields
  (stage 1 step 4 and stage 5 step 5).
- Whether `.snd` has a free header field for `bits`.
- How the program restarts itself cleanly under the stock autorun runner (stage 4 step 4).
- The device's memory, for the float capture limit (stage 0).
