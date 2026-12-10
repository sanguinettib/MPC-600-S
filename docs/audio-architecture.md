# Audio architecture: machine rate, clock emulation, conversion and bit depth

Status: EMULATION is built (branch `vintage-audio`) and described in section 1A, which replaces
sections 5.3, 6 and 8 where they differ. MACHINE (the codec itself at a low rate) is still the
proposal of sections 3, 4 and 9. Target: a personal build on MPC Sample stock firmware 1.3.
Companion: `audio-implementation-plan.md`. Review outcome: section 12.

## 1. Goal

Give the instrument the working concept of an old sampler: the machine has a sample rate, and
everything (recording, playback, effects, conversion) follows from it. Two ways of getting there,
selectable at start-up:

- **MACHINE**: the whole engine runs at a low fixed rate (for example 22.05, 24 or 32 kHz). The
  instrument *is* a low-rate fixed-clock sampler; nothing in the voices is emulated.
- **EMULATION**: the engine runs at full rate and each program plays through a modelled vintage
  converter (its own clock, held samples, optional reconstruction filter).

The present behaviour stays as a third profile, **STANDARD** (44.1 kHz), and is the default.

Out of scope: per-voice hardware clocks (one DAC) and non-standard codec rates (the driver refuses
them).

## 1A. As built: the machine is a rendering stage

Written 2026-12-09 after the first device tests, which showed two wrong turns: asking the user to
convert sounds for the machine, then making hidden converted copies (slow, stale for previews, a
second lifetime to manage). The rule that replaces both:

> **A sound is never changed for the machine. The machine is how a sound is played.**

One setting, **Reader**, chooses how every sound is played; with FIXED, one **Machine** describes
the hardware being imitated. Nothing else has to be set, converted or kept in step.

### The signal path of a note (FIXED)

```
stored sound (as loaded or recorded, any rate, never modified)
   |  machine sample k = input filter at instant k/Fm  ->  + ADC noise  ->  round to Bits
   |  (computed when the clock asks for it; a pure function of the sound and k)
   v
 clock edge at Fm (one clock for the engine)  ->  pitch: 4.12 step through k, STEPPED or SMOOTH
   v
 held value (the DAC)  ->  band-limited step onto the engine's 44.1 kHz grid   (os/reader.h)
   v
 Out Filter (4 poles at 0.45 Fm, per note)  ->  the note's own filter, envelope, pan, sends
```

| Stage | Setting | Choices | What it stands for |
|---|---|---|---|
| Input filter | In Filter | ANALOG, CLEAN, OFF | The anti-aliasing filter ahead of the ADC |
| Input noise | In Noise | OFF, -96 to -54 dB | The hiss of the input stage, added after the filter and before the rounding: it dithers the converter, and it is frozen into the sound (a hash of k) |
| Converter | Bits | 8 COMP, 8-16 | Its word. Linear, or 8 bits mu-law (255) as the companding DACs of the 8-bit machines. Rounded at the sound's own level, before the note's volume, as a DAC ahead of a VCA |
| Clock | Clock | 8.0-48.0 kHz | The machine's one sampling rate. Pitch is a 4.12 step through the machine's samples: STEPPED drops or repeats them, SMOOTH weighs six (Pitch, below) |
| Output | Out Filter | ON, OFF | The reconstruction filter; OFF leaves the hold's images |
| All of it | Machine | four presets, or CUSTOM | One choice that sets every field of the machine |

Presets (figures typical of the kind of machine; none is a measurement, and the noise levels in
particular are estimates to be tuned by ear):

Pitch (`machine.interp`): STEPPED reads the nearest machine sample. SMOOTH is the MPC60's own
interpolation. The machine's two "voice" ROMs (32K each; one holds the top 8 bits, the other the low
4 in its upper nibble) are a single table of 12-bit signed numbers, 3 x 4096 of them, indexed in two's
complement: a symmetric kernel six samples wide at 2048 places per sample. At every place the six
weights add up to exactly 1944 (half way: 6, -159, 1126, 1124, -159, 6). The kernel is sinc(x) through
the window 0.43987 + 0.51048 cos(pi x/3) + 0.05497 cos(2 pi x/3) - 0.00532 cos(pi x) to within 2.2
of 1944; `machine_interp_w` (reader.c) is that formula, rounded and summed as the ROM's (within 4 of
the ROM, 93% within 1). The ROM itself is not in the repository. Its response: -0.3 dB at 10 kHz,
-1.9 dB at 15 kHz, -6 dB at 20 kHz, -14 dB at 25 kHz, -29 dB at 30 kHz. Per voice the last six
machine samples are kept, so a step on costs one new sample, as STEPPED does. MAME's L4003 reads the
nearest sample; that is not what the chip does. Recordings of a real MPC60 (Samples From Mars, free
pack: an 808 bass drum at three hardware pitches, a 909 tom at two) agree with the ROM: no stepping
tones within about 80 dB of the fundamental, where nearest-sample reading gives -57 dB (SMOOTH here:
-93 dB). The same recordings' noise floor falls 15 to 20 dB from 1 kHz to the top, as the emphasis
cut shapes it.

Emphasis (`machine.emph`, MPC 12-BIT only) is the MPC60's pre-emphasis pair. The service manual's
block diagram gives the machine's chain: input gain, analog pre-emphasis (M5238P), level, low-pass
module, sample and hold, PCM77P 16-bit ADC, the L4003 ("custom micro-processor", with its own RAM and
program ROMs), PCM54HP 16-bit DAC shared by the ten outputs, and on each output an 18 kHz LC low-pass
then "amp and de-emphasis". The de-emphasis op-amp (ADC board schematic, IC8/IC9) has 47k across
(6.8k + 1200 pF) in its feedback: a pole at 2.47 kHz, a zero at 19.5 kHz, 18 dB of shelf. Here the
cut is one pole and one zero at the machine's clock (`MACHINE_DE_*`, within 0.2 dB of that curve to
18 kHz), applied per voice on each clock edge after the pitch stage, which is equivalent to the
analog one on the output; the boost is its exact inverse as six weights a machine period apart
(`machine_pre`), folded into the input filter's weights, so it costs nothing per sample. MAME's
L4003 has a digital filter of the same kind (from the MPC3000's import code), 1.3 dB shallower.
The stored word is linear. The specifications speak of a "special non-linear format for reduced
noise", but the 12-bit words on Akai's factory sound disks (SL101 to SL111, about 4.7 million of
them) read as plain linear numbers: tuned percussion has its third harmonic 53 to 56 dB down at
every level, and all but 61 of the 4096 codes occur. The format is 12-bit linear words of the
boosted signal, which is what the preset stores. Not modelled: clipping of the boosted signal; the
pre-emphasis network's own values (assumed the inverse of the de-emphasis, not read from the
schematic).

Out Noise (`machine_hiss` in engine.c) is the machine's output stage: white noise, each side its own,
made ahead of the Out Filter and added to the mix at the end of `engine_render`, whatever plays. It
does not depend on velocity (In Noise does: it is in the stored sample) and is heard in silence.

| Preset | Clock | Bits | In Filter | In Noise | Out Filter | Out Noise | Emphasis | Pitch |
|---|---|---|---|---|---|---|---|---|
| EARLY 8-BIT | 27.5 kHz | 8 COMP | ANALOG | -66 dB | ON | -68 dB | OFF | STEPPED |
| SP 12-BIT | 26.04 kHz | 12 | ANALOG | -72 dB | OFF | -74 dB | OFF | STEPPED |
| MPC 12-BIT (default) | 40 kHz | 12 | ANALOG | -76 dB | ON | -84 dB | ON | SMOOTH |
| LATE 16-BIT | 44.1 kHz | 16 | CLEAN | -90 dB | ON (nothing to do at this clock) | -94 dB | OFF | SMOOTH |

An earlier SMOOTH (a generic interpolation) was built and removed on 2026-12-09, on the belief that
every one of these machines stepped. The MPC60's ROMs and recordings then showed that it does not:
the present SMOOTH is its own six-point filter, and STEPPED stays for the machines that did step.

Why computing machine sample k on demand is right, not merely convenient:

- It gives exactly what a stored copy would (same k, same value, including the dropped and repeated
  samples of pitching), so nothing about the emulation is lost.
- There is nothing to make, so **every path that plays a sound is covered without knowing about
  it**: pads, the sequencer, key maps, file preview while browsing, the take preview, warp and zone
  auditions, effect printing. They all end in an engine voice.
- The machine can change while notes sound, and the original is always what is saved.
- Cost is bounded by the clock, not the pitch: Fm filter evaluations a second per note.

### Where it lives

| Piece | File |
|---|---|
| Band-limited step, clock edges, the plain machine sample (`machine_fetch`), the two inner loops (NEON) | `os/reader.h`, tables in `os/reader.c` |
| Per-engine machine state and filter weights (`e->mach`), the fast machine sample, loop snapping, Out Filter | `os/engine.c` (`render_voice`, `machine_sample`, `machine_now`) |
| Settings, presets, saving with the settings line | `os/prefs.c` (Additional Settings 4) |
| A bounce uses the heard reader and machine | `os/disk.c` (`engine_copy_reader`) |
| Takes kept whole while FIXED is set | `os/record.c` (`take_done`) |

The machine state is owned by each engine because a bounce renders a second engine on another
thread while the first plays. (The first version kept it in file-level variables; that was a race.)

### The other two readers

- **NATIVE**: unchanged, bit for bit. The default.
- **VARIABLE**: a DAC clocked at the sound's rate times the pitch. Here the *sound's own* rate and
  bits are the machine, so the record page's Rate and Bits keep their meaning (sample at 26 kHz,
  12 bits, and it is played back by a 26 kHz clock that follows the pitch: the S-series way).

### Recording

- FIXED: a take is kept whole (44.1 kHz, 16 bits); the machine is applied when it plays. The record
  page's Rate and Bits are ignored while FIXED is set.
- The input gain knob is analog (measured, section 2.2), so the level into the "converter" is the
  user's, as on hardware: a quiet take uses few bits.
- Resample records the outputs, machine included, and the take is played through the machine
  again: input filter, noise, converter and hold a second time, a generation worse, as on the
  hardware (D/A, then A/D again). The record page's Pitch (sample fast, play back low) carries
  over exactly: machine sample k of a sped-up take is what sampling the sped-up signal at Fm gives.
  Differences from hardware: the loop is digital, so no output-stage or cable noise is added, and
  the level into the "converter" is the mix level, not a gain knob. Not yet tried on the device.

### Measured

Host (Apple M-series, relative to NATIVE, 32 stereo notes): VARIABLE 2.3x at pitch, 7.9x two octaves
up; FIXED about 5x (26 kHz ANALOG), 10x (40 kHz ANALOG: the near-rate filter below is long), 7x (26 kHz CLEAN). NATIVE itself is very
cheap (0.6 us a note a block here), so in absolute terms FIXED at 40 kHz is about half of what the
whole worst-case engine with all effects costs. **Not yet measured on the device**: the CPU meter
with 32 notes decides whether CLEAN needs fewer taps.

ANALOG is an 8-pole Butterworth at 0.42 Fm: 12 dB down at Fm/2 and 27 dB at 0.6 Fm. For a sound whose rate is
under 1.5 times the machine's (44.1 kHz on 40 kHz) the same filter is used with everything above
Fm/2 taken off first by a sinc (`machine_analog_near`): the plain table reaches above half the
sound's own rate, and reading it at the sound's frames put a tone at the difference of the two
rates (4.1 kHz, 63 dB under an 808 bass drum, and heard). Every row of weights is also made to
add up to one. A sound below the machine's rate is always rebuilt with CLEAN. It is a
character filter, not a clean one; some of what is above half the clock folds back.

### Known gaps (none hidden)

| Gap | Consequence | Intended fix |
|---|---|---|
| The machine is a global setting, not saved in a project | A project reopens on whatever machine is set | Save Reader and Machine in the project file; decide after use |
| No per-program reader | An S600 program cannot be VARIABLE while drums are FIXED | Deliberately not built: "one machine" is the point. Revisit only if wanted |
| Edit > Convert to 44.1 kHz and "as it sounds" exports imitate NATIVE only | They do not sound like FIXED or VARIABLE | Render them through an engine voice (stage 3) |
| Clocked notes are 16 samples (0.36 ms) late; the click is delayed to match, audio-track latency is not | A take sits 0.36 ms early against clocked notes | Add to the recorder's latency with stage 2 |
| ANALOG is one generic filter | Not any particular machine's | A steeper elliptic model per preset |
| Noise figures are estimates | No published S/N for the SP-1200, MPC60 or the 8-bit machines was found; only the Emax II's (over 90 dB in, 102 dB out) as an anchor for 16 bits | Measure recordings of real machines |
| Out Noise is on the main mix only | Real machines hissed on every output; the USB individual outputs here are clean | Per-output noise, if wanted |
| First note of a new rate pair builds its weights on the audio thread (about 0.2 ms) | Possible click at the smallest period | Build ahead when the setting changes |
| One rate-conversion module (stage 3) not started | The recorder's older converters are still in use; a first `os/src.c` was written and removed until it has callers (commit 8 of the branch) | Stage 3 |

## 2. What we know

### 2.1 Hardware

From inMusic's kernel source (branch `mpc-sample/1.3.0`) and the AK4558 datasheet.

| Item | Fact | Source |
|---|---|---|
| Codec | AK4558 stereo ADC+DAC, I2C bus 2, address 0x10 | `rk3566-az07-ac50.dts`, `ak4558.c` |
| Clocking | RK3566 I2S is clock master; master clock = 512 × rate, from the SoC's fractional divider; bit clock = 64 × rate | `mclk-fs = <512>`, `rockchip_i2s_tdm.c` |
| Driver rates | 8, 11.025, 12, 16, 22.05, 24, 32, 44.1, 48, 88.2, 96, 128, 176.4, 192 kHz | `ak4558_hw_params` |
| Rate limit, firmware 1.3 | None: `convert-rate` only acts on DPCM links; this card is a plain link | `simple-card.c` |
| Rate limit, firmware 1.4 | 44.1 kHz only (`system-clock-frequency = <22579200>`) | 1.4 device tree |
| Format | S32_LE is the only format common to codec and I2S; playback and capture share one rate | `ak4558_dai` |
| Filter controls | `Playback Digital Filter`, `Capture Digital Filter`: Sharp, Short Delay Sharp, Slow, Short Delay Slow. Power-on default is Short Delay Sharp | `ak4558_snd_controls`, register defaults |
| Fifth DAC filter | "Super slow roll-off" (register 06h, bit 2), close to no filter at all. Not exposed by the driver; reachable only by a raw I2C write. The datasheet says the codec's volume control cannot be used with it | datasheet |
| Codec clock limits | 512 × rate is valid in normal speed only (8–54 kHz). Maximum master clock 36.864 MHz | datasheet |

Consequences:

- **22.05, 24, 32 and 48 kHz are inside the codec's specification.** They have not been shown running
  on a device; that is the first thing to test.
- **88.2 and 96 kHz are not usable.** The fixed 512× ratio would need a 45–49 MHz master clock, above
  the codec's maximum. A hardware high-rate mode is therefore dropped; section 4 explains what
  replaces it.
- **The slow roll-off filter is gentle, but not a held DAC.** Approximate datasheet figures, scaling
  with the rate: DAC flat to 0.2 × rate, -3 dB near 0.41 × rate, fully attenuating from 0.87 × rate;
  ADC -6 dB at 0.456 × rate, fully attenuating from 0.76 × rate. At 22.05 kHz the DAC is 3 dB down
  near 9 kHz and passes nothing above 19 kHz. Running the codec at a low rate with this filter mostly
  gives a duller top, with only a little image leakage.

### 2.2 Measured on the device (firmware 1.3.0.12, 2026-12-09)

From `rate-probe` with a cable from line out to line in (`os/probe/rate_probe.c`).

| Question | Result |
|---|---|
| Rates that open (playback and capture together) | 22.05, 32, 44.1 and 48 kHz. **24 kHz is refused** (invalid argument) |
| True rate against the system clock | Within 5 ppm at every rate; master clock exactly 512 × rate |
| Periods | 32, 64, 128 and 256 frames all run without stream errors (one error at 48 kHz, period 32) |
| Memory | 2 GB total, about 1.8 GB available |
| `/dev/i2c-2` | Absent: the super slow filter cannot be reached |
| Controls as the stock app leaves them | Both filters Short Delay Sharp; capture high-pass on; playback volume 255 |
| Loop gain, line out to line in | 0 dB (a -20 dBFS tone returns at -20.0 / -20.3 dBFS left / right) |
| Noise floor of the loop | About -101 dBFS RMS |
| Main volume knob (level probe) | **Digital.** Turning it end to end moved the returning level by 0.0 dB: the panel reports its position and software applies the gain |
| Input gain knob (level probe) | **Analog, ahead of the ADC.** End to end it moved a -20 dBFS tone from about -83 dBFS to clipping: at least 85 dB of range, more than 20 dB of gain at the top. The panel does not report its position |

Response of the DAC and ADC in series, both on the same filter. Frequencies as a fraction of the
rate; the figures are the same at every rate to within 0.02.

| Filter | -1 dB | -3 dB | -6 dB | At 0.45 × rate | Round-trip delay, period 128 | Ringing before the peak |
|---|---|---|---|---|---|---|
| Sharp | 0.46 | 0.48 | 0.49 | -0.5 dB | 304 frames | Yes (-20 dB of the energy) |
| Short Delay Sharp | 0.46 | 0.48 | 0.49 | -0.5 dB | 268 | None (-65 dB) |
| Slow | 0.28 | 0.35 | 0.40 | -10 dB | 271 | Almost none (-58 dB) |
| Short Delay Slow | 0.30 | 0.36 | 0.42 | -8.5 dB | 268 | None (-65 dB) |

So recording and playing back through Short Delay Slow at 22.05 kHz is 3 dB down at 8 kHz, and at
32 kHz at 11.6 kHz. A loop-back at one rate cannot show the DAC's images (the ADC folds each one
back onto its own tone), so image leakage is still unmeasured.

Consequences of the knobs: the input gain knob is a real record level, so quantising a take at
its recorded level (section 8, Level OFF) behaves as on a hardware sampler, and the ADC can be
clipped, so the record page's meter matters. Loop gain depends on that knob (the 0 dB above was
its position that day). The main volume costs converter resolution when turned down, which is
harmless for 12-bit material (its own noise is 27 dB above the converter's).

Effect on the design: NATIVE exists at 22.05 and 32 kHz, not 24 kHz. HELD at 24 kHz is unaffected
(its codec rate is 48 kHz). EMULATION can use 48 kHz. Periods down to 32 frames are available, so
latency at low rates is not a problem.

### 2.3 The engine today

- One compile-time rate, `ENGINE_RATE` 44100, in about 55 places; `fx.c` and `master.c` each have
  their own `SR`; further bare 44100-derived constants sit in `disk.c`, `recorder.h`, `record.c`,
  `zones.c`, `onset.c`, `xl.c`, `mpcsave.c`.
- **Playback** (`render_voice`): 4.12 fixed-point step; each output is the stored sample at or before
  the position. Correct for a machine whose DAC clock equals the engine rate, and only then. For a
  sound at another rate every image of the staircase folds to an unrelated frequency (measured:
  3 kHz sine stored at 29.76 kHz gives tones at 17.3 and 11.3 kHz at about -20 dBc, and more below).
- **Recording**: the take is stored as 16-bit integers at 44.1 kHz, converted by a windowed-sinc
  resampler (Blackman, 4 zero crossings a side), normalized, then rounded to 16/12/8/4 bits, no dither.
- **Rate conversion exists in at least eight places** with four different methods: sinc
  (`recorder.c`), held copy (`rec_convert_44k`, `fxpage.c`), linear (`xpm.c`, `xl.c`), and others in
  `mpcsave.c`, `os.c`, `record.c`, plus a 16-tap sinc for USB clock drift (`alsa_out.c`).
- **Files**: WAV 8/16/24/32-bit and float load into 32-bit float at their own rate, unconverted.
  Programs save float WAV (exact); single sounds save 24-bit WAV or 16-bit `.snd`.
- A sound has no record of its bit depth.

## 3. Rates and the rule

| Name | Symbol | Meaning |
|---|---|---|
| Codec rate | Fc | The rate the AK4558 runs at. One of the driver's rates. |
| Engine rate | Fe | The rate of the audio thread, the mix and all effects. Fc = N × Fe with N a whole number (1, 2, 3 or 4). |
| Sound rate | Fs | The rate a stored sound was sampled at. A property of the sound, saved with it. |
| Machine clock | Fm | The DAC clock of the machine being played. In MACHINE it is Fe. In EMULATION it is a parameter of the program. |

**Rule: rate conversion is explicit and offline.** The real-time path never interpolates to hide a
rate mismatch. Two real-time components relate rates, and both model a converter, not a correction:
the voice reader (section 5) and the converter stage (section 4.1).

## 4. Profiles

| Profile | Fe | Converter stage | Voice reader |
|---|---|---|---|
| STANDARD | 44.1 kHz | Codec at 44.1 kHz, filters untouched | Native hold (today's) |
| MACHINE | 22.05 or 24 kHz (also 11.025, 12, 14.7, 16) | **HELD**: codec at N × Fe (44.1 or 48 kHz), each engine sample held for N codec samples | Native hold |
| MACHINE | 22.05 or 32 kHz | **NATIVE**: codec at Fe, Short Delay Slow Roll-Off | Native hold |
| EMULATION | 44.1 or 48 kHz | Codec at Fe, Short Delay Sharp | Clocked hold, per-program machine model |

A profile is a set of independent settings (engine rate, converter stage, reader); the settings page
offers the profiles, not the raw settings. It is applied by restarting the audio system (section 9).

### 4.1 The converter stage

A thin layer in `alsa_out.c` between the engine and the codec. It makes a converter at Fe out of the
real one at Fc.

- **Output, HELD**: each engine sample is written N times. That is exactly a DAC holding its value:
  the hold's treble droop and the images up to Fc/2 are physically produced, then the codec's own
  sharp filter removes the rest. At Fe = 22.05 kHz, images from 11 to 22 kHz come out at full
  strength, which is the bright edge of an unfiltered old DAC.
- **Output, NATIVE**: N = 1. The codec's slow filter is the reconstruction filter: smoother and
  duller, a machine with a good output filter.
- **Input**: the codec captures at Fc. With N > 1 the stage reduces it to Fe by an input filter and
  then taking every Nth sample. The filter is the recording page's choice: OFF (everything up to
  Fc/2 folds, like a raw converter), ANALOG (a recursive low-pass, section 6) or CLEAN (a half-band
  FIR). With N = 1 the codec's capture filter does the job.

HELD is the recommended form of MACHINE: it has the stronger character, costs nothing, and at
22.05 kHz it uses the codec at 44.1 kHz, the one rate known to work (it would also run on firmware
1.4, and USB audio keeps working because the codec side is still 44.1 kHz). NATIVE is the form
described in the request; it needs the hardware test and gives the subtler result. Both are built;
32 kHz exists only as NATIVE.

### 4.2 Why MACHINE is authentic, and where it is not

With Fe equal to the machine clock, the existing reader is exactly a fixed-rate sampler: a sound at
Fe at root pitch passes untouched, and pitching drops or repeats samples on the machine's own clock.

Differences from a real machine, accepted:

- The voice filter, EQ and effects run at Fe and are limited to Fe/2. On hardware the filters were
  analog and sat after the DAC.
- Built-in material made for 44.1 kHz (the S600 waves, the metronome click) is regenerated or
  converted for Fe at start-up, not played by dropping samples.

### 4.3 EMULATION and the high-rate question

The clocked reader removes the fold-back at any engine rate; that is where the audible gain is. It
does not need a fast codec. What a 2× rate would have added is secondary: images between 22 and
44 kHz that nobody hears, cheaper voices, and less aliasing in the voice filters and drive.

Since the codec cannot run above 48 kHz here, EMULATION runs at 44.1 kHz (USB audio available, all
existing material native) or 48 kHz. If the voice filters prove to alias audibly, the remedy is to
run the voice stage alone at 2 × Fe inside the engine and halve it once per bus; this is deferred
until a need is shown.

## 5. Playback: the voice reader

The reader turns a stored sound into a signal at Fe. It replaces the line in `render_voice` that
picks `s->data[i0]`. Everything after it (filter, envelope, pan, sends) is unchanged and plays the
part of the analog circuitry after a DAC.

### 5.1 Native hold

Today's code. Used in STANDARD and MACHINE.

### 5.2 Clocked hold

Models a DAC that holds each value until its next clock edge, on a clock that is not the engine's.

- At each clock edge the reader fetches the next value and records a *step*: the time of the edge
  as a fraction of an output sample, and the new value minus the old.
- Each step is added to the output as a band-limited step: the ideal step plus a tabulated
  correction (the integral of a windowed sinc) spread over the neighbouring output samples.
- The result is the staircase a real DAC would produce, low-passed to below Fe/2. The droop and the
  images below Fe/2 are there because the staircase is real; images above are removed, not folded.

| Clock model | Edges | Fetch | Behaviour |
|---|---|---|---|
| **Variable** | Fs × pitch ratio, per voice | The next stored sample, each exactly once | S-series style: pitching up never aliases; pitching down brings images into hearing |
| **Fixed** | Fm, constant, **one clock shared by all voices of the engine** | The sample at a 4.12 phase stepped by (Fs / Fm) × pitch ratio | MPC60 / SP style: pitching up drops samples and aliases; pitching down repeats them |

Specification points fixed by the review:

- **Kernel**: one length per engine rate, never changed during a note. About 32 taps with the
  passband ending near 18 kHz at 44.1 kHz, about 30 taps at 48 kHz; 64–128 fractional phases.
- **Shared fixed clock**: a real fixed-rate machine has one clock. Sharing it keeps layered voices
  phase-coherent, makes results repeatable for tests, and bounds the cost (at most Fm edges a second
  per voice).
- **Variable clock at high pitch**: cost grows with the edge rate (two octaves up from 44.1 kHz is
  four edges per output sample). The pitch ratio is capped per voice at a tested limit instead of
  shortening the kernel.
- **Voice end, steal, loop, reverse**: a voice that ends emits a final step to zero and stays alive
  in a drain state until its pending corrections are out. Loop jumps and reverse playback are just
  different fetch orders; the step mechanism does not change.
- **Latency**: half a kernel, on clocked voices only. Synth voices, the click and native-reader
  programs have none, so they are delayed by the same amount in EMULATION, and the recorder's and
  looper's compensation includes it.

### 5.3 Machine model of a program (EMULATION only)

| Field | Values | Default |
|---|---|---|
| Clock | VARIABLE, FIXED | VARIABLE (closest to today's sound, without the fold-back) |
| Fixed clock rate | 8–48 kHz, free | 40.00 kHz |
| Reconstruction filter | OFF, fixed low-pass (cutoff, 2/4/6 poles) | OFF |

Named presets set these fields ("fixed 40 k", "fixed 26 k unfiltered", "variable"); they name a
concept, do not claim a real machine's exact figures, and stay editable.

Deferred: a filter that tracks the clock; a per-voice output word (it belongs on the held values
before the step, not after the level); a CLEAN reader (band-limited interpolation, no hold).

## 6. The sampler front end: one path for every way a sound is made

Recording, resampling, converting a pad's sound and importing a file are the same operation: a signal
at some rate goes through an input stage and comes out as a stored sound. The proposal is one module
with one streaming core, which reads the take chunk by chunk (no whole-take copy) and keeps the Live
Looper's conversion during the pass bit-identical to conversion afterwards.

```
source at Fin ──> input filter ──> sample at Fs ──> level ──> quantise ──> sound (Fs, bits)
 take (at Fe)       OFF               pitch            OFF           bits
 mix bus            CLEAN             (speed-up)       BEFORE BITS   ADC noise
 a stored sound     ANALOG                             AFTER BITS
 a file
```

- **Input filter**. Applied whenever chosen, including when Fs = Fin.
  - OFF: nothing; whatever lies above Fs/2 folds back.
  - CLEAN: linear-phase windowed sinc with a Kaiser window, about 64 zero crossings a side
    (transparent to about 100 dB even between 44.1 and 48 kHz). Offline only, so the cost is fine.
  - ANALOG: a minimum-phase recursive low-pass (4- or 6-pole Butterworth), cutoff a fraction of Fs.
    It rings after the transient, not before, and leaks some aliasing. Where the cutoff is above a
    fifth of Fin the filter runs on a 2× oversampled copy, so its shape is not distorted near the
    top. A steeper elliptic model is deferred.
- **Sample at Fs**: the value of the filtered signal at each sample instant, read with the CLEAN
  kernel at full band. Skipped when Fs = Fin and no pitch is set.
- **Level and quantise**: section 8.

How the profiles record:

| Profile | Path |
|---|---|
| MACHINE, HELD | The converter stage already filtered and reduced the input to Fe (OFF / ANALOG / CLEAN). Default Fs = Fe: the take is the sound, no further conversion. |
| MACHINE, NATIVE | The codec captured at Fe through its slow filter. Default Fs = Fe: no software conversion at all. |
| EMULATION, STANDARD | The take is at Fe; the front end filters and samples at the chosen Fs. |

In MACHINE the recording page's rate list is limited to Fe and below.

## 7. Files, projects and conversion

One conversion module, `src`, replaces every ad-hoc converter. Two qualities: OFFLINE (the CLEAN
kernel) and REALTIME (a short kernel for the USB streams and previews).

**Loading a file or program.** The sound keeps its own rate; nothing is converted silently. A
preference, *Load conversion*, decides what happens when Fs is not what the profile expects:

| Setting | Effect | Default in |
|---|---|---|
| AS IS | Loaded at its own rate. Native reader: plays by drop/repeat, gritty. Clocked reader: plays correctly on its own clock. | STANDARD, EMULATION |
| CONVERT | Converted to Fe with `src` OFFLINE as it loads; bits unchanged | MACHINE |

Sampling a file "through the machine" (the record settings applied to it) already exists as the
Convert Sample page and moves onto the front end; it is not a load option.

Files on the card are never modified by loading. A converted sound is written only when the user
saves; the project then holds sounds at the machine's rate. A project records the profile it was made
in, so loading it under another profile can say so.

**Existing behaviours folded in.** `Convert to 44.1 kHz` becomes "Convert to engine rate", with a
choice: *as it sounds* (rendered through the reader, images included) or *clean*. The effect print,
the `.xpm` layer mix, the 2000XL and MPC 2500 import/export and stems (the stem model needs 44.1 kHz
in and out) call `src` instead of their own loops.

## 8. Bit depth

**Principle: full precision everywhere except where a machine would have had a converter, and
exactly one quantisation at each such point.**

| Stage | Today | Proposed |
|---|---|---|
| Capture buffer | 16-bit integers: a quantisation before the real one | 32-bit float (the codec's 24 bits intact). About 2.2× today's memory per second at 48 kHz, less than today's at 22.05 kHz; the take length shown to the user follows |
| Stored sound | float, bit depth unknown | float, plus `bits` (0 = full precision) saved with the sound |
| Mix, effects, master | float | unchanged |
| To the codec | float to S32 | unchanged; no dither needed |

**Meaning of `bits`**: every value of the sound lies on the grid k / 2^(bits-1). Anything that
changes values (effect print, warp, normalize, conversion, resample, AFTER BITS scaling) sets it
back to 0.

**The quantiser** (the one place a sound's bits are set):

- *Rounding*: to the nearest step, as now.
- *ADC noise* (new, OFF by default): Gaussian noise of about 0.4 step before rounding. Real
  converters sat behind analog noise, which stops fades breaking up; the price is a constant hiss in
  silence (about -76 dBFS at 12 bits, -52 at 8). Worth trying at 12 bits. Seeded from the sample
  position so streaming and batch conversion match.
- *Level*, replacing the Normalize switch:
  - OFF: quantised at the recorded level, as a machine does. Quiet takes use few steps.
  - BEFORE BITS: today's behaviour; all steps used; cleanest.
  - AFTER BITS: quantised at the recorded level, then scaled. Keeps the coarse steps of a quiet take
    while making it loud. (The sound is then off the grid: `bits` = 0.)
- *16 bits from a higher-precision source*: triangular dither, since the intent there is fidelity.
- *FULL* is added to the Bits choices (no quantisation), so a 24-bit file or take stays as it is.

**Export.**

- The 16-bit WAV writer scales by 32767 today, which is not the quantiser's grid; it changes to
  32768 with clamping, as `.snd` and the MPC 2500 writer already do.
- 16-bit WAV and `.snd`: if `bits` is 1–16 the values are written exactly; otherwise triangular
  dither is applied.
- 24-bit WAV: rounded. Float WAV: exact.

Deferred: companded 8-bit formats (µ-law style), which several early samplers used.

## 9. Engine rate as a start-up parameter

`ENGINE_RATE` becomes `engine_rate`, read from preferences before the audio system starts and
constant afterwards. A change of profile saves the preference and restarts the program; nothing in
the real-time path has to cope with a rate changing under it.

| Area | What changes |
|---|---|
| `alsa_out.c` | Opens playback and capture at Fc; the converter stage; period chosen so the engine block stays near 2.9 ms (the list of tried periods gains 64; minimum to be found by test); start-up hold and fade in time, not frames |
| Codec controls | Sets both digital filters for the profile and puts back the values found at start on exit (the driver restores its register cache when the stock app reopens the card). STANDARD touches nothing |
| `engine.c`, `eq.c`, `master.c` | Coefficients and time constants from `engine_rate`; click and fades defined in time; voice filter ceiling stays 0.45 × Fe |
| `fx.c` | `SR` from `engine_rate`; delay lines, comb and all-pass tables allocated and scaled from the rate; insert-effect cost weights re-measured per rate |
| Built-in sounds | S600 waves and the click generated for Fe |
| `seq.c` | Ticks per frame from `engine_rate` (sequences are in ticks and unaffected) |
| `recorder.*`, `record.c`, `zones.c`, `onset.c` | Chunk, pre-roll and analysis windows in time; rate list capped at Fe; memory estimate |
| Latency compensation | From the period, the converter stage and the codec's group delay, which the datasheet gives in samples per filter (ADC about 5 or 19, DAC about 6 or 28), plus the clocked reader's half kernel; checked by loop-back |
| `disk.c`, `xl.c`, `mpcsave.c` | Bounce and export render at Fe; conversions through `src` |
| USB audio | The gadget stays at 44.1 kHz. Available whenever Fc is 44.1 kHz (STANDARD, EMULATION 44.1, MACHINE HELD 22.05, tapped after the hold). Other rates: deferred, by `src` REALTIME on the ring readers |
| Stems | Sounds converted to 44.1 kHz and back with `src` |
| Tests | The host suite keeps running at 44.1 kHz unchanged; new tests run the engine at the other rates |

## 10. Risks and what settles them

| Risk | Consequence | Settled by |
|---|---|---|
| The card does not open, or misbehaves, at 22.05 / 24 / 32 / 48 kHz | No NATIVE form, no 24 kHz HELD, EMULATION at 44.1 only. MACHINE HELD at 22.05 kHz is unaffected | Probe on the device (plan, stage 0) |
| The SoC's divider does not give the exact master clock | Slight pitch error at that rate | Probe reads the clock tree; a loop-back tone measures the true rate |
| Minimum period at low rates is larger than hoped | Higher latency in NATIVE (HELD keeps the codec's period) | Probe tries the sizes |
| The clocked reader costs too much at full polyphony | Lower pitch cap, or a shorter kernel at 44.1 kHz | Benchmark on the device early in its stage |
| Float capture uses too much memory | Shorter maximum take | Probe reports memory; chunked conversion avoids the second copy |
| The super slow filter is unreachable or unusable | NATIVE keeps the ordinary slow filter | Probe checks for the I2C device; purely optional |
| Filter settings left behind for the stock app | Stock app sounds different after exit | Restore on exit; a power cycle resets the codec anyway |

## 11. Verification

- **Host tests** (in the existing suite): spur levels of each reader for a sine at several rate
  ratios (the clocked reader must keep every non-harmonic component below a stated floor); step
  response of the band-limited step; voice end and drain; shared-clock repeatability; front-end
  streaming equals batch, bit for bit; converter stage hold and reduce; quantiser statistics; round
  trips of `bits` through each file format; the whole suite at 44.1 kHz unchanged.
- **On the device**: loop-back cable from output to input; tones and sweeps per profile and filter;
  true rate and latency per profile; the CPU meter under a fixed test project.

## 12. Review outcome

An independent review checked the first draft against the code, the kernel source and the codec
datasheet. What changed as a result:

| Finding | Change |
|---|---|
| 88.2 kHz needs a master clock above the codec's maximum | Hardware high-rate mode dropped; EMULATION at 44.1 / 48 kHz (4.3) |
| The slow filter alone is subtle; a software hold at Fe cannot help | HELD converter stage added: codec at N × Fe (4.1) |
| A fifth, near-filterless DAC setting exists but is not exposed | Recorded as an optional probe item (2.1) |
| Fixed clock per voice would be incoherent and unbounded | One shared clock (5.2) |
| Voice end, kernel changes, latency of unclocked voices unspecified | Specified (5.2) |
| Output word placed after band-limiting is wrong | Deferred (5.3) |
| CLEAN kernel too short for 100 dB | About 64 zero crossings a side (6) |
| ANALOG filters distorted near the top at low Fin | 2× internal oversampling; elliptic deferred (6) |
| 16-bit WAV writer is off the quantiser grid; `bits` not invalidated by edits | Writer fixed; `bits` rule stated (8) |
| ADC noise on by default would add hiss | Off by default (8) |
| Whole-take float copy doubles memory | Chunked streaming core (6) |
| More converters and 44100 constants than listed | Lists corrected (2.3, 9) |
| Latency table should follow the filter, not the rate | Changed (9) |

Confirmed by the review: the firmware 1.3 and 1.4 rate behaviour, the clock path, the validity of
the low rates and 48 kHz, the description of the existing reader and recorder, the spur measurements,
and the dither choices. Not verified by anyone yet: anything on a real device.
