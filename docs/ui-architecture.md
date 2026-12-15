# Frame processing and UI ownership

1. `panel.c` translates hardware messages into a frame of button edges, holds, pad velocities, releases, encoder movement and absolute controls. Look at `input_begin`, `input_push` and late-release processing for gesture timing.
2. `main.c` registers `os_frame` with `panel_run`. `os.c` handles shutdown, USB mode and busy states, then MIDI, shared keys, transport and page-specific dispatch. A locked panel can still receive external MIDI.
3. The physical pad path resolves modifiers before normal playing. [navigation.c](../os/navigation.c) owns the Shift pad actions and the wheel helpers. Button shortcuts and temporary Mute routing remain in `os_frame`. The screen determines whether a pad plays, selects, edits or types.
4. A handler reads the cursor and program state in `struct os`, applies edits and draws into the UI buffer. Shared rendering primitives and LCD schemes live in `lcd.c`. The device sends changed rows asynchronously.
5. `draw_toast` runs late. Disk, mixer, sequence and effects questions dismiss earlier messages. A toast records the active question so its own validation feedback stays visible. LEDs provide a second view of selection, mute and playback. Verify both the screen and the physical state.

## Check the top buttons

The LCD has 26 columns numbered 0–25. Include both brackets when counting a key label and leave a free column between labels. A right-aligned B3 label starts at 26 minus its length. Keep the positions of recurring actions consistent across confirmations.

Default reserves 16 pixels for the keys. 2000XL tabs occupy 20 pixels. Use `lcd_clear_keys` before replacing the keys in a dialog. Dense effects pages use `lcd_rows` in `os_frame` to fit below the tabs. The Step grid derives its ruler, note rows and Nudge dialog from the grid origin in `step.c`. Check both 8 and 16 rows and the bottom cell after changing it.

## Trace a wrong mixer action

Check the entry point, bank, track type and program type. Shift + Pad 9 from outside the mixer cycle and B3 on the Effects send page request pads. B1 on USB Indiv Out follows the selected source. Follow `os_shift_pad` → `seq_mixer_open` → `seq_mixer_frame` → `mixer_pads_frame` or track handling. The preferred view is `mixer_pads`. The displayed view is `mixer_padview`, subject to `pad_view_ok`. Check fader pickup and the first pad hit after a change. Compare `test_mixer_pads` and `test_mixer` in [test.c](../os/test.c).

For missing pad hits, check both input filters. `play_during_adjust` in [os.c](../os/os.c) tells the next panel read which pages use the normal Pad Thresh while the slider or K1–K3 move. The panel keeps extra vibration filtering for Shift and Erase combinations, Mute, wheel presses and pages where hits trigger edits. Track selection and wheel pan still use `os_ctl_busy`. In the pad mixer, when a hit selects another pad, control positions received in the same frame establish pickup without changing the new pad’s settings. See `test_mixer_play_while_moving`, `test_live_send_knobs`, `test_play_during_adjust` and `test_mixer_knob_shake`.

## Trace a missing or obscured prompt

Check the active question flag, the frame that sets it, the frame that consumes B1 or B3 and the deferred action. Capture the frame while an earlier message is still active. Test cancel, accept and the first following frame. In `disk.c`, the pending action allows the working message to draw before I/O.

See [navigation](navigation.md), [UI rules](ux-guidelines.md) and [screenshots](testing.md).
