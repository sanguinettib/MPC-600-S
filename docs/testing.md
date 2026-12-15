# Verification

From the repository root with Zig, Make and Python 3 installed, run the following targets.

| Command | Coverage |
|---|---|
| `make test` | Host tests, control gestures, sample and sequence processing, project round trips and benchmarks |
| `make test-ui` | Host tests with the normal layout preference and again with 2000XL forced, followed by pixel comparisons for both runs |
| `make` | Static ARM64 Linux binary and SD package in `bin/` |
| `unzip -t bin/mpc-os.zip` | Package integrity |
| `python3 tools/build_manual.py build/os/ui build/os/manual.html` | Manual with the captured displays embedded, after test-ui |

The macOS host build uses Zig's Linux headers with the shims in `tools/macos-host/`. The tested configuration is Apple Silicon and Zig 0.17.1. A local `os/local.mk` can override compiler settings. If the compiler cache is unwritable, set `ZIG_GLOBAL_CACHE_DIR` to an absolute writable directory. The test executable prints a summary. Assertions in optional ASR sections still evaluate UI actions and are counted as skipped in builds without those effects.

Run layout tests sequentially as in `make test-ui`, or give each test process its own working directory containing `build/os/`. The browser fixtures use paths relative to the working directory, even when screenshots go to separate folders.

## What to inspect

- `test_disk_feedback` checks messages raised inside active questions. `test_fx_chain_io` covers legacy defaults, full control ranges, malformed chains and routing limits. `test_stem_switches` measures the rendered audio after switches recorded on another track.
- `test_storage_recovery` exercises independent event storage, a silent stem beside an automated track, adjacent gated notes in mono export, file failure, truncated metadata and missing or truncated audio. `test_disk` checks that overwriting a project preserves an existing recovery folder.
- `test_load_long_names` checks preview paths and confirmed deletion with a shared 63-byte prefix. `test_xpm` checks that a kit with no usable audio leaves the destination and track routing intact. `test_replace_export` covers renamed stems, selective replacement, failed writes and preservation of unrelated and edited WAVs.
- `test_zones` checks wheel limits after trimming the last zone. `test_repeat_held_pad` compares both key orders for MIDI 16 Levels velocity.
- `test_usb_pcm` checks signed samples and index conversion across the 32-bit boundary. It does not open an ALSA device.
- `test_mixer_pads`, `test_mute_hold`, `test_help_and_locate` and `test_fx_layout` cover controls and transitions. For a wrong gesture, begin with decoded input and check both the action and the release frame.
- Compare changed PPMs in `build/os/ui/` and `build/os/ui-xl/` against the prior build. The save check omits its temporary folder row and bottom rule. The LOAD browser checks omit the temporary folder path. The Insert Effects checks cover the top 48 pixels to exclude the live CPU meter. After reviewing an intentional change, run `python3 tools/check_ui.py build/os/ui --update` and inspect the baseline diff. The baseline targets the public build.

## Hardware pass

In the pad mixer, strike soft and firm hits while sweeping the fader and each send knob. Switch pads mid-sweep and check the new pad’s level and sends. Move the controls without touching the pads and listen for accidental triggers. Repeat the soft hits on Main, Sample and Effects.

Use a spare card with disposable copies. Check the original and XL layouts, MIDI overdub during export, return from a held Mute, fader pickup and first pad hit after switching track types. Verify interrupted saves, a full card and successful recovery. Compare exported stems against a soloed sequence and check song transitions. Exercise USB in, out and individual outs with different clocks. Measure worst block duration, dropped periods and sequencer skips while playing dense patterns and saving. Average host timing alone cannot predict those results.
