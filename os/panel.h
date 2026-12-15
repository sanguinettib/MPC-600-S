// The MPC Sample's front panel, as the MPC 600 S sees it: the 320 x 240 display, the pads,
// buttons, knobs, slider and wheel, and their lights.
//
// A frame works like this: panel_run reads whatever the panel has sent, turns it into one
// struct input, calls the OS's frame function with a struct ui to draw into, then sends the
// display and the lights whatever changed. Nothing here knows about the OS's screens.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define UI_W 320
#define UI_H 240

// The buttons, each a bit in struct input's held, down and up. The order is ours; what each
// sends is in panel.c.
enum {
    IN_PLAY, IN_STOP, IN_SEQ_REC, IN_SEQ, IN_SAMPLE, IN_SAMPLE_REC, IN_SAMPLE_SELECT, IN_SHIFT,
    IN_ERASE, IN_NOTE_REPEAT, IN_TAP_TEMPO, IN_LEVELS, IN_LOOP, IN_CHOP, IN_MUTE, IN_PAD_FX,
    IN_KNOB_FX, IN_PAD_BANK, IN_B1, IN_B2, IN_B3, IN_MINUS, IN_PLUS, IN_ENCODER, IN_N
};

// The note each pad sends, pad 1 (bottom left) to pad 16.
extern const unsigned char INPUT_PAD_NOTE[16];

// One frame of input: what happened since the last frame, and what is held now.
struct input {
    unsigned held;     // buttons down now: bit (1u << IN_*)
    unsigned down, up; // pressed, let go, this frame
    int shift;         // SHIFT held
    int encoder;       // the wheel, in steps (+ clockwise)
    int encoder_press; // the wheel pushed
    int knob_moved[3], knob[3]; // K1-K3: moved this frame, and where to (0..127)
    int fader_moved, fader;     // the slider
    int main_moved, main;       // the main volume knob
    int pad_hit[16];      // a pad pressed this frame: its velocity, else -1
    int pad_pressure[16]; // pressure on a held pad this frame, else -1
    int pad_release[16];  // let go this frame
    int pad_down[16];     // held now
    int bank_jump;        // PAD BANK held and pad 1-8 pressed: bank A-H (1..8) to go to; 0 none
    int mute_hold;        // MUTE down now: pads pressed meanwhile are the Track Mute page's
    long long pad_us[16];  // when each pad hit this frame came from the panel (monotonic microseconds)
    int pad_late_us[16];   // how long it waited for this frame (0 in the tests): recorded that much earlier
};

// What the panel holds between frames.
struct input_dev {
    unsigned held;
    int bank_jumped;            // a jump made while PAD BANK was held: its release steps no bank
    int mute_used;              // a pad pressed while MUTE was held: its release is not a press of MUTE
    unsigned char pad_eaten[16]; // pads pressed for a jump: their release is not a pad's
    int pad_down[16];
    long long pad_on_ms[16]; // when each pad last went down, to tell a bounce from a press
    unsigned pad_bounces;    // repeated note-ons for a pad still held, ignored
    unsigned late_up;        // buttons let go in the frame they were pressed: their release, next frame
    // The knobs, the slider and the main volume (K1-K3, main, slider): the last value taken, and
    // one far from it held back until the next reading confirms it (-1 none). A lone reading far
    // off is noise from the panel, not a turn.
    int ctl_last[5], ctl_held[5], ctl_known[5];
    int ctl_confirms[5];   // readings so far that agree with the one held back
    long long ctl_held_ms[5]; // when the one held back first came (the main volume waits MAIN_HOLD_MS)
    long long ctl_ms;      // the last knob, slider or wheel movement (or wheel push)
    int pad_on_vel[16];    // the velocity of each pad's last press
    unsigned rejected;     // readings and pad hits thrown away as noise (not light pads: see light)
    unsigned light;        // pad hits under the Pad Threshold, ignored
    // The page buttons (CONFIRM_BUTTONS in panel.c) count only as a whole press: their note-on
    // waits here until the release comes, at least CONFIRM_MIN_MS later. A stray note-on alone,
    // or a note-off alone, is not a press.
    unsigned confirm_pending, confirm_shift;
    long long confirm_ms[32];
    unsigned ghosts;       // page-button note-ons never confirmed, for the log
    long long pad_hit_ms;  // the last pad press taken: the wheel and the cursor buttons close after
                           // it are the panel shaking (see PAD_SHAKE_MS)
    long long wheel_ms;    // the last wheel step taken: a turn under way is not a shake
    // A control at rest flickers between two neighbouring readings (63, 64, 63 ...). The value
    // passed on (ctl_out): from rest, a move of at least CTL_DEAD readings; turning, one more step
    // the same way; back the other way, CTL_DEAD again. At rest again after CTL_REST_MS.
    int ctl_out[5], ctl_out_known[5], ctl_dir[5];
    long long ctl_move_ms[5];
    int play_during_adjust; // use normal pad sensitivity while mixing sounds
    long long knob_ms;     // the last knob or slider move taken: the cursor's buttons close after are the panel shaking
    unsigned flicker;      // readings of a control at rest, passed over
};

// A new frame: nothing happened yet, held things as the panel holds them (dev NULL: nothing).
void input_begin(struct input *in, const struct input_dev *dev);
// The releases held over from the last frame (input_dev's late_up), into this one. 1 if any.
int input_late_releases(struct input_dev *dev, struct input *in);
// One message from the panel (three bytes, status first) into the frame and the panel state.
void input_push(struct input_dev *dev, struct input *in, const unsigned char m[3]);
unsigned panel_flicker(void); // knob, slider and volume readings passed over as a control at rest flickering
int input_down(const struct input *in, int button);

// A frame to draw. px is the whole display, one 0xRRGGBB word a pixel, row after row.
struct ui {
    uint32_t *px;
    struct {
        unsigned char index, r, g, b; // 0..127 each
    } led[16];
    int nled;                       // pads whose light to set this frame
    int meter_left, meter_right;    // the output meters: five lights each, a bit a light
    int track_led;                  // the track lights A-H: 0..7, or -1 for none
    unsigned button_mask;           // buttons whose light to set: bit (1u << IN_*)
    unsigned char button_level[IN_N]; // 0 off, 1 dim, 2 bright
    int64_t now_ms;                 // the time; tests set it, 0 reads the clock
    int wake_ms;                    // another frame in this long, even with no input; 0 none
    int play_during_adjust;         // pads can be played while moving the slider or knobs
    int quit;                       // stop after this frame
};

void ui_wake(struct ui *u, int ms); // another frame within ms (the soonest asked wins)
void ui_present(struct ui *u);      // the frame as drawn so far, onto the display now (a long job showing how far it is)
void ui_quit(struct ui *u);
void ui_clear(struct ui *u, uint32_t color);
void ui_led(struct ui *u, int pad, int r, int g, int b);
void ui_button_led(struct ui *u, int button, int level);
void ui_meter(struct ui *u, int left, int right);

// The frame function: 1 to stop.
typedef int (*ui_frame)(struct ui *u, const struct input *in, void *state);

// Opens the display and the panel, and runs frames until one says stop. 0, or 1 when the
// display or panel could not be opened.
int panel_run(ui_frame frame, void *state);
// More to wait on besides the panel (the MIDI inputs): a frame runs when one has
// something, at most every PANEL_EXTRA_MS. fds fills out with up to max and returns how many.
#define PANEL_EXTRA_MS 4
void panel_set_extra_fds(int (*fds)(int *out, int max));
// The two-colour buttons' lights: 0 both colours, 1 the first only, 2 the second only.
void panel_set_bicolour_style(int style);
unsigned panel_pad_bounces(void); // pad bounces ignored so far, for the log
unsigned panel_rejected(void);    // knob jumps and ghost pad hits ignored so far, for the log
unsigned panel_light(void);       // pad hits under the Pad Threshold ignored so far, for the log
int panel_pad_threshold(void);
// Pad hits since the last call, how many waited over 10 ms for a frame, and the longest wait (ms).
void panel_pad_timing(unsigned *hits, unsigned *over10, unsigned *max_ms);
int panel_take_note(char *out, size_t n);
int panel_parse(const unsigned char *b, int n, unsigned char out[][3], int max); // bytes to messages (tests) // a KNOB FX press and the raw bytes before it, once, for the log
// The display's backlight: 1 (dimmest) to PANEL_BACKLIGHT_LEVELS (full). Nothing happens where
// there is no backlight to set. It is put back as found when panel_run ends.
#define PANEL_BACKLIGHT_LEVELS 6
void panel_set_backlight(int level);
int panel_backlight_step(int level, int max); // the kernel's step for a level, of max steps (tests)
// The lightest pad hit that counts (velocity 1..60; default 30).
void panel_set_pad_threshold(int velocity);
