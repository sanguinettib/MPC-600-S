# Controls and navigation

The panel labels use 1–16. [os_shift_pad](../os/navigation.c) takes 0–15. These are the shared assignments when the active page accepts normal shortcuts. Naming, dialogs and dedicated modes can take over the pads.

| Shift + pad | Action | Shift + pad | Action |
|---|---|---|---|
| 1 | Toggle Full Level | 9 | Open mixer, then cycle views |
| 2 | Halve bars | 10 | Toggle Timing Correct |
| 3 | Double bars | 11 | Resample |
| 4 | Toggle count-in | 12 | Song |
| 5 | Master effects | 13 | Trim for the current instrument |
| 6 | Halve tempo | 14 | Timing Correct settings |
| 7 | Double tempo | 15 | Warp, then S-series timestretch |
| 8 | MIDI settings | 16 | Recall Save/Load mode and type |

## Screen families

| Entry | Screen or action | Context and exit |
|---|---|---|
| SEQ | Main Play/Record | Repeated presses select sequence, track and program in turn |
| Shift + SEQ | Step Edit and grid | SEQ returns to Main on ordinary pages |
| TAP TEMPO with Shift | Metronome | Stores its return page |
| NOTE REPEAT | Repeat held pads | Release to stop. Shift opens rate and arpeggiator settings |
| MUTE | Track Mute | Tap to stay, hold and release to return on supported pages. Shift unmutes all |
| SAMPLE | Sound editing or S600 | B keys cycle groups. Shift opens Program Config for drum tracks |
| SAMPLE SELECT | File browser | Check program and pad in the heading. Shift opens Save Sample |
| SAMPLE REC | Sample, audio track, conversion and stems | Repeated presses cycle recording views |
| LOOP or CHOP | Loop or zone editing | Shift + LOOP toggles reverse |
| LEVELS | Velocity or pitch across pads | Shift opens configuration |
| KNOB FX or PAD FX | Live effects or Print Effects | KNOB FX cycles V2.2 views. CLASSIC has separate sends and inserts |
| Shift + Pad 9 | Pad mixer, track mixer, USB outputs | Drum programs open on pads. MIDI and S600 skip pad mixing |
| Shift + Pad 8 then B1 | Additional Settings | B3 cycles six pages. B1 returns to MIDI |
| Shift + Pad 16 | Save, load, export and USB data | First entry defaults to Save Project. USB mode holds the display until released |
| Shift + SAMPLE REC or SEQ REC | First or second help page where supported | B2 returns. On Main the keys move backward or forward by bar |

## LOAD file list

| Button | On a file | On a 2000XL project folder |
|---|---|---|
| B1 | Back | Back |
| B2 | Toggle preview | Load the project |
| B3 or wheel press | Load | Open the folder |
| Shift + B1 | Rename | Back |
| Shift + B2 | Request deletion | Toggle preview |

Sample Select and LOAD share the preview setting. With preview enabled, pause on an XPM drum kit and play the pads to audition it. In Zone Assign, B2 opens Edit Zones. K1 adjusts the start and K2 adjusts the end.

Sequence copy, event copy, bar copy, erase, naming, auto sampling and MULTI edits are local flows. See the [operator manual](manual/manual.html) for field-level instructions and [frame processing](ui-architecture.md) for dispatch order.
