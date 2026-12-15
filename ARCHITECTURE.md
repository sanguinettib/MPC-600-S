# MPC 600 S architecture

This map describes the current fork. Start with a symptom and follow the corresponding path.

| Symptom | Start here | Follow through |
|---|---|---|
| Wrong page, shortcut or cursor | [Navigation](docs/navigation.md) | [Frame processing](docs/ui-architecture.md) and [interface rules](docs/ux-guidelines.md) |
| A pad changes the wrong sound | [Data model](docs/data-model.md) | `active_track`, `os_set_program`, `os_pad_push` and `seq_track_slot` |
| A note is early, late or missing | `os/seq.c` | `seq_record_hit_late`, `seq_audio_block`, `play_range`, `engine_render` |
| A sound differs on playback | [Audio design, section 1A](docs/audio-architecture.md) | `os/engine.c`, `reader.h`, `reader.c`, `fx.c` and `master.c` |
| Export differs from playback | [Storage](docs/storage.md) | `seq_snapshot`, `os_export_pads`, `export_render` and `wav_finish` |
| Dropouts or prolonged silence | `os/alsa_out.c` | Check sequencer skips, block time, ALSA underruns and USB fill separately |

## Execution and ownership

```text
Panel MIDI → input_push → os_frame → screen handler → LCD buffer → display thread
External MIDI ───────────────┘             │
                                          ├─ engine events → live pad and voice state
                                          └─ sequencer lock → tracks and transport
ALSA period → engine_render → seq_audio_block → voices → mix → Master → device
Disk page → save or load on UI thread
          → export worker → private sequencer and engine → staged WAV
```

- [main.c](os/main.c) connects the peripheral drivers to the OS. The host tests supply input and a framebuffer directly. See [testing](docs/testing.md) for the boundary.
- The UI owns programs, selection, editing and undo. The display thread submits dirty pixels to the device. A held control can request a later frame without another input message.
- The live engine consumes queued events. Keep allocation and file operations out of its render loop. The sequencer shares a mutex with editing. After a bounded wait it accumulates missed frames for the next block. The skip counter measures this separately from an ALSA underrun.
- [seq_snapshot.c](os/seq_snapshot.c) copies event storage under that mutex. Disk I/O and rendering happen after release. Large projects still need lock time for copying. Snapshots have their own mutex and lifecycle.
- [export.c](os/export.c) rebuilds offline pad, keymap, routing and EQ state. It borrows sample data while the disk job prevents panel edits. Program edits and sample retirement must stay excluded during export. A sequencer snapshot alone does not own the sample buffers.
- Recording moves captured frames through [recorder.c](os/recorder.c). Time stretching and stem separation have separate workers in [warp.c](os/warp.c) and [stems](os/stems). USB device mode and individual outputs have hardware-specific code in [usbmode_hw.c](os/usbmode_hw.c).

## Maintaining the map

[Known limitations](docs/known-issues.md) lists unresolved tradeoffs. The [audio implementation plan](docs/audio-implementation-plan.md) records design history and proposed work. New behavior should be documented alongside its implementation, regression test and musician-facing instructions.
