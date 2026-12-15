// The sequencer's screens: the main screen (Play/Record and Track Data pages) and
// Timing Correct, plus the transport buttons, which work from any screen.
#pragma once
#include "os.h"

void seq_go_main(struct os *s); // SEQ: opens the main screen, or flips its page
void seq_screen_frame(struct os *s, struct ui *u, const struct input *in);
void seq_tc_open(struct os *s);
void seq_tc_frame(struct os *s, struct ui *u, const struct input *in);
void seq_tc_pad(struct os *s, int note); // a pad hit picks the notes Move Existing works on
void seq_metro_frame(struct os *s, struct ui *u, const struct input *in);
void seq_repeat_open(struct os *s); // Shift + NOTE REPEAT: the Note Repeat page
void seq_repeat_frame(struct os *s, struct ui *u, const struct input *in);
void seq_program_frame(struct os *s, struct ui *u, const struct input *in);
int seq_program_pad(struct os *s, struct ui *u, int slot); // 1 when the hit finished a Copy or Swap
void seq_erase_open(struct os *s);
void seq_erase_frame(struct os *s, struct ui *u, const struct input *in);
void seq_erase_pad(struct os *s, int note); // a pad hit picks the notes to erase
void seq_clear_sequence(struct os *s, int n); // sequence n exactly as a new one (Erase's <Clear Sq>)
void seq_copy_open(struct os *s);
void seq_copy_frame(struct os *s, struct ui *u, const struct input *in);
void seq_copy_pad(struct os *s, int pad); // a pad picks the sequence to copy to
void seq_copyev_open(struct os *s); // SHIFT + ERASE: Copy Events
void seq_copyev_frame(struct os *s, struct ui *u, const struct input *in);
void seq_copyev_pad(struct os *s, int note); // a pad hit picks the notes copied
void seq_copybars_open(struct os *s);
void seq_outs_open(struct os *s); // SHIFT + Pad 9 on the mixer: USB Indiv Out
void seq_outs_frame(struct os *s, struct ui *u, const struct input *in);
void seq_outs_pad(struct os *s, int slot);
void seq_copybars_frame(struct os *s, struct ui *u, const struct input *in);
void seq_mixer_open(struct os *s);
void seq_mixer_frame(struct os *s, struct ui *u, const struct input *in);
int outs_message(const struct os *s, unsigned char *m, int max); // the outputs for LA DAW (SysEx), its length
void seq_tracks_heard(struct os *s); // the engine told each track's mute/solo (caller holds the lock)
void seq_mixer_pad(struct os *s, int pad); // a pad hit picks the channel: pad bank * 16 + pad
void seq_rename_song(struct os *s); // SHIFT + B2 on the Song page: the song's name
void seq_rename_sound(struct os *s); // ERASE on the Sample page's Sample: the selected pad's sound, renamed
void seq_rename_word(char *buf, int *pos, const char *word); // renaming a track: a pad's word at the cursor
void seq_rename_overlay(struct os *s, struct ui *u, const struct input *in); // the rename box, over the page
void seq_transport(struct os *s, struct ui *u, const struct input *in);
void seq_lights(struct ui *u, struct os *s);
