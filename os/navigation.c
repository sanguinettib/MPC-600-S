// Shared wheel behavior and the sixteen hardware-labelled Shift shortcuts.
// Pad indices here are zero-based. The screen handlers own their local controls.
#include "os.h"
#include "seq_screen.h"
#include <stdio.h>

// SHIFT + turn moves the cursor (Wheel Turn VALUE), or the turn alone does (FIELD).
static int wheel_turn_moves(const struct os *s, const struct input *in) {
    return in->encoder && (s->wheel_fields ? !in->shift : in->shift);
}

int os_wheel_moves(const struct os *s, const struct input *in) {
    if (in->encoder_press) return in->shift ? -1 : 1;
    // One field a frame: a fast turn's 2s and 3s (and turns piling up in a frame) speed values up
    // but would skip fields.
    return wheel_turn_moves(s, in) ? (in->encoder > 0) - (in->encoder < 0) : 0;
}

int os_wheel_value(const struct os *s, const struct input *in) {
    return wheel_turn_moves(s, in) ? 0 : in->encoder;
}

int os_cursor_step(const struct os *s, const struct input *in, int cursor, int n) {
    int d = os_wheel_moves(s, in);
    return n > 0 ? ((cursor + d) % n + n) % n : cursor;
}

// Shift + Pad 2 and 3: the sequence halved or doubled, asking first when notes would be lost or
// could be copied. Shift + Pad 6 and 7: the BPM halved or doubled, asking about compensation.
// Each shows the main page, where the question is.
static void whole_sequence(struct os *s, struct ui *u, int pad) {
    struct seq *sq = &s->seq;
    if (s->screen != OS_MAIN) seq_go_main(s);
    pthread_mutex_lock(&sq->lock);
    struct seq_sequence *q = &sq->sequence[sq->current];
    int bars = q->bars, used = seq_used(q), tempo = q->tempo10;
    int half = bars / 2 < 1 ? 1 : bars / 2, twice = bars * 2 > SEQ_MAX_BARS ? SEQ_MAX_BARS : bars * 2;
    int lost = seq_events_from(q, (uint32_t)half * (uint32_t)seq_bar_ticks(q));
    pthread_mutex_unlock(&sq->lock);
    char msg[32];
    switch (pad) {
    case 1: // half the bars, keeping the first half
        if (bars == 1) {
            os_toast(s, u, "Sequence is 1 bar");
        } else if (lost) {
            s->seq_ask = SEQ_ASK_BARS, s->ask_bars = half;
        } else {
            os_undo_save(s, "Half Seq");
            seq_set_bars(sq, sq->current, half, 0);
            snprintf(msg, sizeof msg, "Bars: %d", half);
            os_toast(s, u, msg);
        }
        break;
    case 2: // twice the bars
        if (twice == bars) {
            os_toast(s, u, "Sequence at its longest");
        } else if (used) {
            s->seq_ask = SEQ_ASK_BARS, s->ask_bars = twice;
        } else {
            os_undo_save(s, "Double Seq");
            seq_set_bars(sq, sq->current, twice, 0);
            snprintf(msg, sizeof msg, "Bars: %d", twice);
            os_toast(s, u, msg);
        }
        break;
    case 5: // half speed
        if (tempo / 2 < 300) os_toast(s, u, "BPM would be below 30");
        else s->seq_ask = SEQ_ASK_BPM_HALF;
        break;
    case 6: // double speed
        if (tempo * 2 > 3000) os_toast(s, u, "BPM would be above 300");
        else s->seq_ask = SEQ_ASK_BPM_DOUBLE;
        break;
    }
    ui_wake(u, 1);
}

void os_shift_pad(struct os *s, struct ui *u, int pad) {
    struct seq *sq = &s->seq;
    switch (pad) {
    case 1: case 2: case 5: case 6:
        whole_sequence(s, u, pad);
        break;
    case 3: {
        pthread_mutex_lock(&sq->lock);
        sq->count_in = !sq->count_in;
        int on = sq->count_in;
        pthread_mutex_unlock(&sq->lock);
        os_toast(s, u, on ? "Count-In: Enabled" : "Count-In: Disabled");
        break;
    }
    case 9: {
        pthread_mutex_lock(&sq->lock);
        if (sq->tc != TC_OFF) {
            s->tc_last = sq->tc;
            sq->tc = TC_OFF;
        } else {
            sq->tc = s->tc_last;
        }
        int off = sq->tc == TC_OFF;
        pthread_mutex_unlock(&sq->lock);
        os_toast(s, u, off ? "Timing Correct: Off" : "Timing Correct: On");
        break;
    }
    case 8: // Open on pads when available. Repeated presses cycle tracks, USB and pads.
        if (s->screen == OS_MIXER && s->mixer_padview) {
            s->mixer_pads = 0;
            seq_mixer_open(s);
            os_toast(s, u, "Mixer: Tracks");
        } else if (s->screen == OS_MIXER) {
            seq_outs_open(s);
        } else {
            int again = s->screen == OS_OUTS;
            s->mixer_pads = 1;
            seq_mixer_open(s);
            if (again && s->mixer_padview) os_toast(s, u, "Mixer: Pads");
        }
        break;
    case 13:
        if (s->screen == OS_TC) s->cursor_tc = 0; // pressed again: the first field
        else seq_tc_open(s);
        break;
    case 0:
        s->full_level = !s->full_level;
        os_toast(s, u, s->full_level ? "Full Level: Enabled" : "Full Level: Disabled");
        break;
    case 11: // Shift + Pad 12: Song
        song_open(s);
        break;
    case 14: // Shift + Pad 15: Warp, again the S-Series Timestretch
        warp_open(s);
        break;
    case 4: // Shift + Pad 5: Master Effects
        master_open(s);
        break;
    case 12: // Shift + Pad 13: the Trim page (the S600's, on an S600 program)
        os_open_trim(s);
        break;
    case 10: // Shift + Pad 11: Resample
        record_open_resample(s);
        break;
    case 7: // Shift + Pad 8: MIDI Settings
        if (s->screen == OS_MIDI) s->cursor_midi = 0; // pressed again: the first field
        else midi_open(s);
        break;
    case 15: // Shift + Pad 16: Save/Load, on the mode and type last used (SAVE PROJECT the first time)
        if (s->disk_used) disk_open(s, s->disk_mode, s->disk_type);
        else disk_open(s, DISK_SAVE, DISK_PROJECT);
        break;
    }
}
