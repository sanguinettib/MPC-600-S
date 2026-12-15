# MPC 600 S

Sampler and sequencer OS for the **Akai MPC Sample**, based on the design of the MPC 3000 operating system: page layout, sequencer structure, timing correct and swing. Runs from the SD card via the stock autorun mechanism; the internal firmware is not modified. Remove the card to return to the stock OS.

<p align="center"><img src="docs/img/tour.gif" alt="A tour of the MPC 600 S screens" width="480"></p>

## This fork

This is a personal fork of [LA-2500/MPC-600-S](https://github.com/LA-2500/MPC-600-S) by Lanny C. It adds the features below; everything else is the original. To try them without compiling, download **[MPC-600-S-OS-v2.2J-fork.1.zip](https://github.com/sanguinettib/MPC-600-S/releases/download/v2.2J-fork.1/MPC-600-S-OS-v2.2J-fork.1.zip)** ([release notes](https://github.com/sanguinettib/MPC-600-S/releases/tag/v2.2J-fork.1)) and install it as described under Install. The Download section further down is the original's: its manual, Quick Start and Stems models are in the [original releases](https://github.com/LA-2500/MPC-600-S/releases), and the OS there does not include these features.

Tested only on an MPC Sample with stock firmware 1.3.

### From upstream 2.2J

The source and the download above include selected [upstream 2.2J changes](https://github.com/LA-2500/MPC-600-S/commit/995586c).

- In LOAD, B2 toggles preview, Shift + B1 renames and Shift + B2 asks before deleting. On a 2000XL project folder, B2 loads the project and Shift + B2 toggles preview.
- Audition XPM kits with the pads, use Sample Select for other file types, and edit zones before assigning them.
- 16 Levels works over MIDI. The main slider picks up the current track before changing tracks.
- The fork retains its USB audio implementation and streaming WAV exporter. Export now uses 128-frame audio blocks.

### Ensoniq ASR-10 effects: not in this fork

Upstream 2.2 added the 50 effects of the Ensoniq ASR-10, as the ASR-10's own effect programs converted to C. Those programs, their parameter tables and the ASR-10's display font are Ensoniq's, and nothing here licenses them, so this fork's source and its builds leave them out: `os/asr_hall.c`, `os/asr_hall_params.inc`, `os/asr_hall_tab.inc`, `os/asr_rNN.c`, `os/asr_gen.inc` and `os/lcd_font_asr.h`. The public build includes the Effects page, its sends, inserts and input chain, with the MPC 600 S's own effects.

The build finds the files by itself: with them in `os/` (from upstream) the ASR-10 effects are built in; without, the ASR-10 category and the ASR-10 Look setting are not shown. Where the text below, the help pages or the manual mention the ASR-10 effects, they describe upstream's build.

### Sound Reader

A setting for how every sound is played (Additional Settings, page 3):

- **NATIVE**: as in the original.
- **VARIABLE**: each sound is played as a DAC clocked at the sound's own rate times its pitch would play it. Pitched up it does not alias; pitched down the DAC's images become audible.
- **FIXED**: every sound is played as one old sampler would play it. The machine has a clock rate, a bit depth (8 to 16 bits, or 8 bits companded), an input filter, input noise, an output filter, output noise, stepped or interpolated pitch and, for the MPC preset, the MPC60's treble emphasis. Four presets set all of these at once: EARLY 8-BIT, SP 12-BIT, MPC 12-BIT and LATE 16-BIT.

With FIXED, sounds on the card are never changed. What the machine would have stored is computed while a note plays, so the machine can be changed at any time, and previews, new recordings and Resample all go through it.

Limits:

- The presets' noise levels and filters are estimates for each kind of machine, not measurements of real units. The MPC preset's emphasis follows the MPC60 service manual's schematic; its interpolated pitch follows the six-point filter table in the MPC60's sound-chip ROMs (as a fitted formula; no ROM data is included), checked against recordings of a real MPC60.
- FIXED costs several times the processing of NATIVE per voice. This has been measured on a computer only, not on the device.
- The machine is one global setting, not saved per project.

The design is described in [docs/audio-architecture.md](docs/audio-architecture.md), section 1A.

### Display and pads

- **Backlight**: display brightness, 1 to 6.
- **Pad Bright**: pad light brightness, 1 to 6.
- **Lit Pads**: ALL lights every pad; WITH SOUND lights only the pads of the current bank that have a sound.
- **Selected pad**: on the pages that work on one pad (Sample, Loop, the browser, recording and others), the selected pad is lit in a different colour.
- **Muted pads** light red (white if Pad Lights is RED), on the Track Mute page and on the pages that show the bank's sounds.
- **Playing pads** flash for a moment when their sound starts, played by hand or by the sequencer.

### Pad mixer

On a drum program, Shift + Pad 9 opens the mixer on the selected pad’s bank, even after using the track mixer. The Mixer button on the Effects page also opens on pads. The highlighted Pad or Trk label tells you what the controls affect.

- A pad hit selects the pad and plays it.
- Slider: the pad's Volume. Wheel: its pan. These are the values on the sound's own pages.
- B1 and B2: Pad Mute and Pad Solo, the same ones as on the Track Mute page.
- K1 to K3 (FX Routing V2.2): the pad's own sends to buses A, B and C, added to its track's sends. Saved with the program; programs saved before load with the sends at 0.
- Shift + Pad 9 again: the track mixer (opening on the active track), then USB Indiv Out, then the pads again.
- An S600 or S600 MULTI program is one instrument across the pads, and a MIDI track has no sounds, so there the mixer shows the tracks.

### Controls and saving

- **MUTE held**: the Track Mute page is up while MUTE is held, from the main and editing pages, and letting go returns to the page before. A quick press opens the page to stay, as in the original.
- **NOTE REPEAT** pressed while a pad is already held makes that pad repeat. In the original the pad had to be pressed after NOTE REPEAT.
- **Saving** shows a progress bar for saves that write sounds. Sounds are synced to the card every 1 MiB, so the bar follows what is on the card.

### Settings pages

Additional Settings is six pages, one subject each, in the same fixed-size font as every other page: Lights and Controls, Sequencer, Sound Reader, Recording, USB, Effects. (Upstream 2.2 draws its settings in a smaller font to fit three pages; this fork does not.)

One font everywhere. Upstream 2.2 uses a half-size font on several pages; here every page is in the standard 26 x 15 character grid:

- Effects page and Print Effects: a field a row; B2 reads `<Params>` / `<Effect>`.
- Grid: the title names the track and the selected row. With 8 rows each row has its pad's number; 16 rows are too low for letters, so rows have a mark instead.
- Track Mute: six letters a cell; longer names lose spaces, then vowels (`Sequence01`: `Sqnc01`).
- Mixer sends: bus and level, then the effect's first eight letters, under each knob.
- Help: long sections run over more pages.
 With Reader FIXED, the recording pages show MACHINE for Sample Rate, Bit Rate and Anti-Aliasing, because the machine sets them.

## Video manual

<p align="center"><a href="https://youtu.be/MTibHXiCgGk"><img src="https://img.youtube.com/vi/MTibHXiCgGk/hqdefault.jpg" alt="MPC 600 S video manual on YouTube" width="480"></a></p>

The full video manual on YouTube (53 min, in chapters): installation, sequencing, timing correct and swing, the arpeggiator, S600 programs, sampling, effects, saving and loading. **[Watch on YouTube](https://youtu.be/MTibHXiCgGk)**

## Download

| | |
|---|---|
| **[⬇ OS v2.2A (MPC-600-S-OS-v2.2A.zip)](../../releases/latest/download/MPC-600-S-OS-v2.2A.zip)** | SD-card package |
| **[⬇ Quick Start (PDF)](../../releases/latest/download/MPC-600-S-Quick-Start.pdf)** | Installation, 3 pages |
| **[⬇ Operator's Manual v2.2A (PDF)](../../releases/latest/download/MPC-600-S-Manual-v2.2A.pdf)** | Full reference |
| [⬇ Stems models (107 MB, optional)](../../releases/latest/download/MPC600S-stems.zip) | Required only by the Stems page |

Links resolve to the latest release. Earlier versions: [Releases](../../releases).

## Install

1. Extract **MPC-600-S-OS-v2.2A.zip**. Copy the `autorun` folder to the SD card root (FAT32 or exFAT). Do not rename or edit its files: the stock runner verifies `autorun.check` (SHA-256) before execution.
2. Power on with the card inserted. The stock OS boots; the MPC 600 S stops it and takes over the display and panel within 45 s of power-on.
3. Stock OS: power off, remove the card. Update: replace the `autorun` folder. User data in `MPC600S/` is not touched.

Press **SHIFT + SAMPLE REC** for help on supported pages. On Play/Record it moves back by bar. Procedure and troubleshooting: [Quick Start](../../releases/latest/download/MPC-600-S-Quick-Start.pdf).

## Specifications

| | |
|---|---|
| Sequencer | 99 sequences × 99 tracks, 96 PPQN; songs; Step Edit; Note Repeat; arpeggiator with step patterns and pattern editor |
| Timing correct | MPC 3000, MPC60, MPC 2000 and SP12 swing |
| Metronome | Click during audio takes and after Live Looper takes selectable (default off) |
| Sampling | 7–44.1 kHz, 16/12/8/4-bit, anti-alias filtered; sources: line in, INST (left channel, mono, 40 Hz HPF, 0–30 dB gain), mic, USB audio (UAC2) |
| Programs | MPC (drums); S600, taken from Akai's S-series samplers: a two-oscillator synth on each pad, envelopes, filters (incl. ladder low-pass), LFO; S600 MULTI: multisample instruments, 32 keygroups of two velocity zones, key tracking (KEY>PAN, KEY>FILTER, KEY>LEVEL, KEY>ENV) and instrument templates |
| Multisampling | Auto Sampler (you play each note; pitch detected, mapped by pitch and velocity on completion); Auto Map from file names and pitch detection (YIN); Root Auto-Detect for S600 sounds |
| Live Looper | One-pass takes dropped onto pads while the sequence keeps looping; layers without stopping; delete last take; conversion during the pass (IMMEDIATE) or after the first loop (AFTER 1ST LOOP), bit-identical either way; MIDI footswitch start/stop (AUDIO REC) |
| Footswitch | Any MIDI channel and CC, learned from one press; polarity worked out automatically (AUTO), or set |
| Recording defaults | Global start values on Additional Settings 4: sample rate (29.76 kHz; slider rates or SET to any), bit rate (12), anti-aliasing, normalize, Input Thru, mode |
| Editing | Trim, loop, zones (pad marks, equal regions, or TRANSIENT: a zone at every drum hit), warp, S-series timestretch, print effects; audio tracks; resampling |
| Stem separation | Open-Unmix UMX-HQ on device: drums, bass, vocals, music; up to 20 s per sound |
| Effects | V2.2 Effects page: three send effects (A, B, C on the mixer's K1–K3), 8 inserts on any track or pad, an input chain; reverbs, delays, modulation, drives, amps, cabinets and EQs; no fixed effect limit, a CPU meter that warns at 75%; track mixer with EQ; master EQ and compression |
| Storage | Save/Load to any folder on the card; one sequence on its own; WAV export of tracks, mixes and mixdowns |
| Modern MPC kits | Drum programs (.xpm) of MPC Software 2/3, MPC Beats, MPC One / Live / X / Key, Force and their expansions: load, with chain WAVs cut into their hits and each pad's layer chosen (loudest, by number, or all mixed at their tuning, level and pan); save, as .xpm with 24-bit WAVs |
| Other machines | MIDI files (tracks chosen, onto empty tracks); MPC 1000 / 2500 / 500 sequences (.ALL, .SEQ), programs (.PGM with WAVs, start and end points) and projects (.PRJ); saving as an MPC 2500 project (.PRJ, .ALL, .PGM, WAVs) |
| Controls | Knob Mode: CATCH, JUMP or SCALE for K1–K3 and the slider |
| USB audio | Out: the full master mix (after Master FX, before the main volume) to a computer, 44.1 kHz stereo, through the device's USB audio gadget; follows the computer's clock |
| Display / audio | 320 × 240 DRM framebuffer; 44.1 kHz |
| Build | C; static aarch64 (musl) via `zig cc` |

## Screens

<table>
<tr>
<td align="center"><img src="docs/img/main_playing.png" width="260" alt="Main page"><br><sub>Main page</sub></td>
<td align="center"><img src="docs/img/timing_correct.png" width="260" alt="Timing Correct and swing"><br><sub>Timing Correct and swing</sub></td>
<td align="center"><img src="docs/img/s600_env1.png" width="260" alt="S600: envelopes"><br><sub>S600: envelopes</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/s600_filter.png" width="260" alt="S600: ladder filter"><br><sub>S600: ladder filter</sub></td>
<td align="center"><img src="docs/img/multi_kg.png" width="260" alt="S600 MULTI: keygroups"><br><sub>S600 MULTI: keygroups</sub></td>
<td align="center"><img src="docs/img/multi_kt.png" width="260" alt="S600 MULTI: key tracking"><br><sub>S600 MULTI: key tracking</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/autosampler_rec.png" width="260" alt="Auto Sampler"><br><sub>Auto Sampler</sub></td>
<td align="center"><img src="docs/img/livelooper.png" width="260" alt="Live Looper"><br><sub>Live Looper</sub></td>
<td align="center"><img src="docs/img/record.png" width="260" alt="Sample New Sound"><br><sub>Sample New Sound</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/zones_transient.png" width="260" alt="Zone Assign: TRANSIENT"><br><sub>Zone Assign: TRANSIENT</sub></td>
<td align="center"><img src="docs/img/stems.png" width="260" alt="Stem separation"><br><sub>Stem separation</sub></td>
<td align="center"><img src="docs/img/inserts_reverb.png" width="260" alt="Insert effects"><br><sub>Insert effects</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/mixer.png" width="260" alt="Track mixer"><br><sub>Track mixer</sub></td>
<td align="center"><img src="docs/img/input_fx.png" width="260" alt="Input effects"><br><sub>Input effects</sub></td>
<td align="center"><img src="docs/img/master_comp.png" width="260" alt="Master effects"><br><sub>Master effects</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/arp_edit.png" width="260" alt="Arpeggiator: pattern edit"><br><sub>Arpeggiator: pattern edit</sub></td>
<td align="center"><img src="docs/img/step_edit.png" width="260" alt="Step Edit"><br><sub>Step Edit</sub></td>
<td align="center"><img src="docs/img/title.png" width="260" alt="Title"><br><sub>Title</sub></td>
</tr>
</table>

## Developing the OS

Start with the [architecture map](ARCHITECTURE.md), [hardware shortcuts](docs/navigation.md) and [test guide](docs/testing.md). The separate [audio design](docs/audio-architecture.md) includes historical proposals. Section 1A describes the implemented reader.

## Building

Requires [Zig](https://ziglang.org/) and Python 3.

```sh
make          # bin/mpc-os and bin/mpc-os.zip (SD-card package)
make test     # host test suite
make test-ui  # host tests and display regression checks
```

Manual source: `docs/manual/manual.html`; PDF via `tools/build_manual.py`. Arpeggiator presets: `tools/arp_presets.py` → `os/arp_presets.h`. Autorun packer: `tools/make_autorun.py`.

## Contact

Lanny C (LA). Questions and bug reports: doctorbnetwork@gmail.com

Video: [youtube.com/@DoctorbNetwork](https://www.youtube.com/@DoctorbNetwork)

## Licence

MIT: see [LICENSE](LICENSE).

## Credits

- Stem separation: [Open-Unmix](https://github.com/sigsep/open-unmix-pytorch) UMX-HQ (MIT). `tools/stems` generates the model files.
- MPC, MPC Sample and the S-series are trademarks of Akai Professional. This project is not affiliated with or endorsed by Akai. Machines are named only to identify the features taken from them.
