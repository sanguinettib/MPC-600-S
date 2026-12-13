#include "alsa_out.h"
#include "fx.h"
#include "os.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

#define SOUND_LINK "/dev/snd/by-path/platform-sound"
#define RATE ENGINE_RATE
#define MAX_PERIOD 1024
#define MAX_CHANNELS 4
#define RT_PRIORITY 80
// Start-up, without a pop: silence while the codec settles (all through the title screen), the
// codec's volume brought up from where the start script left it (0) gradually, the speaker amp
// switched on after that, then the sound faded in.
#define START_HOLD (RATE * 3)       // 3 s of silence
#define START_FADE (RATE * 8 / 10)  // then 0.8 s to full level

static struct {
    int fd, channels, period;
    int in_fd, in_channels; // the audio input, read a period at a time before each output period
    struct recorder *rec;
    struct master *master;
    struct engine *engine;
    _Atomic float *main_gain;
    pthread_t thread;
    atomic_int stop;
    atomic_uint xruns;
    atomic_int settled; // START_HOLD of silence has been played: the speaker amp may go on
} out = {.fd = -1, .in_fd = -1};

// Whether the built-in speaker is playing, and whether the built-in mic is the input. Input
// Thru plays through the speaker, except from the mic, which would hear it and feed back.
static atomic_int speaker_live = 1, mic_live;

static void mask_only(struct snd_pcm_hw_params *hw, int param, unsigned value) {
    struct snd_mask *m = &hw->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof *m);
    m->bits[value >> 5] = 1u << (value & 31);
}

static struct snd_interval *interval(struct snd_pcm_hw_params *hw, int param) {
    return &hw->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static void interval_only(struct snd_pcm_hw_params *hw, int param, unsigned value) {
    struct snd_interval *i = interval(hw, param);
    memset(i, 0, sizeof *i);
    i->min = i->max = value;
    i->integer = 1;
}

static void hw_any(struct snd_pcm_hw_params *hw) {
    memset(hw, 0, sizeof *hw);
    memset(hw->masks, 0xff, sizeof hw->masks);
    for (int p = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; p <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; p++) {
        struct snd_interval *i = interval(hw, p);
        i->min = 0;
        i->max = UINT_MAX;
    }
    hw->rmask = ~0u;
    hw->info = ~0u;
}

static int configure_as(int fd, int channels, int period, int periods, int capture, unsigned format) {
    struct snd_pcm_hw_params hw;
    hw_any(&hw);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_FORMAT, format);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, (unsigned)SNDRV_PCM_SUBFORMAT_STD);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, (unsigned)channels);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_RATE, RATE);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, (unsigned)period);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_PERIODS, (unsigned)periods);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) != 0) return -1;

    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof sw);
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = (snd_pcm_uframes_t)period;
    sw.xfer_align = 1;
    sw.start_threshold = capture ? 1 : (snd_pcm_uframes_t)period * 2; // the input starts on the first read
    sw.stop_threshold = (snd_pcm_uframes_t)period * (snd_pcm_uframes_t)periods;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) != 0) return -1;
    return ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
}

static int configure(int fd, int channels, int period, int periods, int capture) {
    return configure_as(fd, channels, period, periods, capture, (unsigned)SNDRV_PCM_FORMAT_S32_LE);
}

static int find_card(void) {
    char link[64];
    ssize_t n = readlink(SOUND_LINK, link, sizeof link - 1);
    if (n <= 0) return -1;
    link[n] = 0;
    char *c = strstr(link, "controlC");
    if (!c) return -1;
    int card = 0;
    for (c += 8; *c >= '0' && *c <= '9'; c++) card = card * 10 + (*c - '0');
    return card;
}

static void nap_ms(int ms) {
    struct timespec t = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&t, 0);
}

// The stock app may still be closing the device when we start.
static int open_pcm(int card, int capture) {
    char path[32];
    snprintf(path, sizeof path, "/dev/snd/pcmC%dD0%c", card, capture ? 'c' : 'p');
    for (int i = 0; i < 50; i++) {
        int fd = open(path, (capture ? O_RDONLY : O_WRONLY) | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            int flags = fcntl(fd, F_GETFL);
            if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
            return fd;
        }
        if (errno != EBUSY) return -1;
        nap_ms(100);
    }
    return -1;
}

static inline int32_t to_s32(float x) {
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    return (int32_t)(x * 2147483392.0f);
}

// Returns 0, or -1 for an error the stream cannot recover from.
static int write_frames(const int32_t *buf, int frames) {
    while (frames > 0) {
        struct snd_xferi x = {.buf = (void *)buf, .frames = (snd_pcm_uframes_t)frames};
        if (ioctl(out.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0) {
            int done = (int)x.result;
            if (done <= 0) return 0;
            buf += done * out.channels;
            frames -= done;
            continue;
        }
        if (errno == EINTR || errno == EAGAIN) continue;
        if (errno == EPIPE) {
            atomic_fetch_add(&out.xruns, 1u);
            if (ioctl(out.fd, SNDRV_PCM_IOCTL_PREPARE) != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static void flush_denormals(void) {
#ifdef __aarch64__
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    fpcr |= 1ull << 24; // FZ
    __asm__ volatile("msr fpcr, %0" : : "r"(fpcr));
#endif
}

// One period of input, as stereo floats. 0, or -1 when the input has failed for good.
static int read_input(int32_t *raw, float *in) {
    int frames = out.period;
    int32_t *at = raw;
    while (frames > 0) {
        struct snd_xferi x = {.buf = at, .frames = (snd_pcm_uframes_t)frames};
        if (ioctl(out.in_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) == 0) {
            int done = (int)x.result;
            if (done <= 0) break;
            at += done * out.in_channels;
            frames -= done;
            continue;
        }
        if (errno == EINTR || errno == EAGAIN) continue;
        if (errno == EPIPE) { // an overrun: start again, the gap reads as silence
            atomic_fetch_add(&out.xruns, 1u);
            if (ioctl(out.in_fd, SNDRV_PCM_IOCTL_PREPARE) != 0) return -1;
            memset(at, 0, (size_t)frames * (size_t)out.in_channels * sizeof *at);
            break;
        }
        return -1;
    }
    for (int i = 0; i < out.period; i++) {
        in[i * 2] = (float)raw[i * out.in_channels] / 2147483648.0f;
        in[i * 2 + 1] = (float)raw[i * out.in_channels + 1] / 2147483648.0f;
    }
    return 0;
}


// ---- USB audio in: the computer's audio, from the USB audio gadget ----
//
// The gadget runs on the computer's clock, not the codec's, so it has its own thread, which
// reads it into a ring. The audio thread takes a period from the ring each time round, reading
// it a hair faster or slower (a few hundred ppm at most, by linear interpolation) to keep the
// ring half full: the two clocks drift apart, and this follows the drift without a click.

#define USB_RING 8192 // frames, a power of two

// Reading a ring between its frames: a 16-tap windowed sinc (Blackman, 0.95 of Nyquist), 256
// phases read between. Linear reading here was a tester's "extra noise" on sounds taken through
// USB: as the clocks drift, its error swept through the high end (-17 dB at 9 kHz; this: -78 dB).
#define RD_TAPS 16
#define RD_PHASES 256
static float rd_tab[RD_PHASES + 1][RD_TAPS];
static void rd_init(void) {
    static int done;
    if (done) return;
    done = 1;
    for (int p = 0; p <= RD_PHASES; p++) {
        double fr = (double)p / RD_PHASES, sum = 0;
        for (int k = 0; k < RD_TAPS; k++) {
            double x = (k - (RD_TAPS / 2 - 1)) - fr; // the taps around the point: -7..+8
            double s = fabs(x) < 1e-9 ? 0.95 : sin(M_PI * x * 0.95) / (M_PI * x);
            double w = fabs(x) >= RD_TAPS / 2 ? 0 : 0.42 + 0.5 * cos(M_PI * x / (RD_TAPS / 2)) + 0.08 * cos(2 * M_PI * x / (RD_TAPS / 2));
            rd_tab[p][k] = (float)(s * w), sum += s * w;
        }
        for (int k = 0; k < RD_TAPS; k++) rd_tab[p][k] /= (float)sum;
    }
}
// The stereo frame at pos (frames all told) of a ring of USB_RING frames.
static void rd_frame(const float *ring, double pos, float *l, float *r) {
    unsigned a = (unsigned)pos;
    double pf = (pos - floor(pos)) * RD_PHASES;
    int pi = (int)pf;
    float u = (float)(pf - pi), sl = 0, sr = 0;
    const float *c0 = rd_tab[pi], *c1 = rd_tab[pi + 1];
    for (int k = 0; k < RD_TAPS; k++) {
        float c = c0[k] + u * (c1[k] - c0[k]);
        const float *f = &ring[((a - (RD_TAPS / 2 - 1) + (unsigned)k) & (USB_RING - 1)) * 2];
        sl += c * f[0], sr += c * f[1];
    }
    *l = sl, *r = sr;
}
#define USB_FILL 1024 // the fill the readers to the computer steer to: about 23 ms
// The input's: 13 ms. The reader takes 128 frames at a time and the USB device hands over 64 or
// so, so the fill moves about 100 frames either side of this (simulated with the clocks 300 ppm
// apart and packets up to 1 ms late: 471 to 677); a gap is called under 272.
#define USB_IN_FILL 576
#define USB_IN_CHUNK 64 // frames the USB device hands over at a time, where it will: 1.5 ms (else 256)
static struct {
    atomic_int run, live, present;
    int fd, format, bytes;
    pthread_t thread;
    float ring[USB_RING * 2];
    atomic_uint written; // frames written, all told
    double read;         // where the audio thread reads, in frames all told
    int waiting;         // audio thread: starved, and silent until the ring is back at the fill
    double ratio;        // how far it moves for each output frame
    double trim;         // the part of that learnt over time: how far the computer's clock is from the codec's
} usb = {.fd = -1, .ratio = 1.0};


// The USB streams' threads: real time, below the audio thread, so a busy screen cannot hold
// them up long enough for the computer's side to run dry (a gap, and the ring started again).
static int start_usb_thread(pthread_t *t, void *(*fn)(void *)) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param param = {.sched_priority = RT_PRIORITY - 10};
    pthread_attr_setschedparam(&attr, &param);
    int rc = pthread_create(t, &attr, fn, 0);
    pthread_attr_destroy(&attr);
    if (rc != 0) rc = pthread_create(t, 0, fn, 0);
    return rc;
}

// Gaps in the USB audio, for the log: the ring started again (starved or overrun), or the
// gadget's own buffer ran over or dry (the computer and the MPC out of step for a moment).
static atomic_uint usb_in_gaps, usb_out_gaps;
unsigned alsa_out_usb_gaps(unsigned *out_gaps) {
    *out_gaps = atomic_load(&usb_out_gaps);
    return atomic_load(&usb_in_gaps);
}

// The USB input in more detail, for the log: what each gap was, the computer's clock against the
// codec's, and how full the ring has been since last asked.
static atomic_uint usb_in_starved, usb_in_overrun, usb_in_xruns;
static atomic_int usb_in_ppm, usb_in_fill_lo = INT_MAX, usb_in_fill_hi = -1;
int alsa_out_usb_in_stats(struct usb_in_stats *st) {
    st->starved = atomic_load(&usb_in_starved), st->overrun = atomic_load(&usb_in_overrun);
    st->xruns = atomic_load(&usb_in_xruns);
    st->ppm = atomic_load(&usb_in_ppm);
    st->fill_lo = atomic_exchange(&usb_in_fill_lo, INT_MAX), st->fill_hi = atomic_exchange(&usb_in_fill_hi, -1);
    return atomic_load(&usb.live) && st->fill_hi >= 0; // live, and audio has come in
}

// A stream on the USB audio gadget: each of its cards (UAC2Gadget, and UAC2Gadget_1 when the
// individual outs are on), the first that takes `channels` in one of the formats. *bytes: the
// sample size taken. The stock stereo function and the outs' 8-channel one are told apart this way.
static int usb_stream_card = -1; // the card usb_stream opened last
static int usb_stream(int capture, int channels, int period, int periods, int *bytes) {
    static const struct { unsigned format; int bytes; } FORMATS[] = {
        {SNDRV_PCM_FORMAT_S16_LE, 2}, {SNDRV_PCM_FORMAT_S24_3LE, 3}, {SNDRV_PCM_FORMAT_S32_LE, 4},
    };
    for (int card = 0; card < 16; card++) {
        char path[48], id[32] = "";
        snprintf(path, sizeof path, "/proc/asound/card%d/id", card);
        int f = open(path, O_RDONLY | O_CLOEXEC);
        if (f < 0) continue;
        ssize_t n = read(f, id, sizeof id - 1);
        close(f);
        if (n <= 0 || strncmp(id, "UAC2Gadget", 10) != 0) continue;
        snprintf(path, sizeof path, "/dev/snd/pcmC%dD0%c", card, capture ? 'c' : 'p');
        if (access(path, F_OK) != 0) continue; // the outs have no input
        int fd = open_pcm(card, capture);
        if (fd < 0) continue;
        for (size_t i = 0; i < sizeof FORMATS / sizeof FORMATS[0]; i++) {
            if (configure_as(fd, channels, period, periods, capture, FORMATS[i].format) == 0) {
                *bytes = FORMATS[i].bytes;
                usb_stream_card = card;
                return fd;
            }
            ioctl(fd, SNDRV_PCM_IOCTL_HW_FREE);
        }
        close(fd);
    }
    return -1;
}

static void *usb_thread(void *arg) {
    (void)arg;
    unsigned char raw[256 * 2 * 4];
    while (atomic_load(&usb.run)) {
        struct pollfd p = {.fd = usb.fd, .events = POLLIN};
        if (poll(&p, 1, 100) <= 0) continue; // nothing from the computer: try again, so it can stop
        struct snd_xferi x = {.buf = raw, .frames = 256};
        if (ioctl(usb.fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) != 0) {
            if (errno == EPIPE) {
                // The gadget's buffer ran over. Prepared again it must be started again too: a
                // prepared input has nothing to read, so the poll above would wait on it for good.
                ioctl(usb.fd, SNDRV_PCM_IOCTL_PREPARE), ioctl(usb.fd, SNDRV_PCM_IOCTL_START);
                atomic_fetch_add(&usb_in_gaps, 1u), atomic_fetch_add(&usb_in_xruns, 1u);
            } else if (errno != EAGAIN && errno != EINTR) nap_ms(10);
            else nap_ms(1); // real time: never spin on a stream with nothing to give
            continue;
        }
        unsigned w = atomic_load_explicit(&usb.written, memory_order_relaxed);
        for (int i = 0; i < (int)x.result; i++) {
            float v[2];
            for (int c = 0; c < 2; c++) {
                const unsigned char *s = raw + (i * 2 + c) * usb.bytes;
                int32_t a = usb.bytes == 2 ? (int32_t)(int16_t)(s[0] | s[1] << 8) << 16
                          : usb.bytes == 3 ? (int32_t)((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24)
                                           : (int32_t)((uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24);
                v[c] = (float)a / 2147483648.0f;
            }
            unsigned at = (w + (unsigned)i) & (USB_RING - 1);
            usb.ring[at * 2] = v[0], usb.ring[at * 2 + 1] = v[1];
        }
        atomic_store_explicit(&usb.written, w + (unsigned)x.result, memory_order_release);
    }
    return 0;
}

static int usb_open(void) {
    rd_init();
    if (usb.fd >= 0) return 0;
    int fd = usb_stream(1, 2, USB_IN_CHUNK, 32, &usb.bytes); // the same 2048 frames of room, in shorter chunks
    if (fd < 0) fd = usb_stream(1, 2, 256, 8, &usb.bytes);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    usb.fd = fd;
    atomic_store(&usb.written, 0u);
    usb.read = 0, usb.ratio = 1.0, usb.trim = 0;
    atomic_store(&usb.run, 1);
    if (start_usb_thread(&usb.thread, usb_thread) != 0) {
        close(fd);
        usb.fd = -1;
        return -1;
    }
    ioctl(fd, SNDRV_PCM_IOCTL_START);
    return 0;
}

static void usb_close(void) {
    if (usb.fd < 0) return;
    atomic_store(&usb.live, 0);
    atomic_store(&usb.run, 0);
    pthread_join(usb.thread, 0);
    ioctl(usb.fd, SNDRV_PCM_IOCTL_DROP);
    close(usb.fd);
    usb.fd = -1;
}

// A period from the ring into in (stereo), steering the ring's fill to USB_IN_FILL. Silence while
// the computer sends nothing. A gap starts and ends with a fade a period long, not a step.
#define USB_STEER 0.002 // the most the fill's error, and what is learnt, each move the reading: 2000 ppm
#define USB_LEARN 1e-7  // of the error a period: slow enough not to swing (with USB_STEER, just damped)
static void usb_take(float *in, int frames) {
    unsigned w = atomic_load_explicit(&usb.written, memory_order_acquire);
    double fill = (double)w - usb.read;
    // The fill steered to: USB_IN_FILL at the codec's usual 128 frames a period. A longer period
    // (256 or 512, where the codec will not take 128) needs four of its own in hand, or every
    // period would be the ring's last.
    const double target = frames * 4 + RD_TAPS > USB_IN_FILL ? frames * 4 + RD_TAPS : USB_IN_FILL;

    // Starved: silence until the ring is back at the fill, from where the reading stopped. (It
    // used to go back by the fill each period: with the computer gone quiet, the last 23 ms
    // played round and round, and a gap was counted, and logged to the card, 40 times a second.)
    // Overrun: on again at the fill behind the writer.
    int over = fill > USB_RING - frames * 2;
    if (fill < frames + RD_TAPS || over || (usb.waiting && fill < target)) {
        memset(in, 0, (size_t)frames * 2 * sizeof *in);
        if (!usb.waiting && atomic_load_explicit(&usb.live, memory_order_relaxed) && w > 0) // once a gap
            atomic_fetch_add(&usb_in_gaps, 1u), atomic_fetch_add(over ? &usb_in_overrun : &usb_in_starved, 1u);
        usb.waiting = 1;
        if (over) usb.read = (double)w - target;
        if (usb.read < 0) usb.read = 0;
        usb.ratio = 1.0 + usb.trim;
        return;
    }
    int resumed = usb.waiting;
    if (resumed) usb.read = (double)w - target, fill = target; // on again a fill behind the writer: what was left from before the gap is old
    if ((int)fill < atomic_load_explicit(&usb_in_fill_lo, memory_order_relaxed)) atomic_store_explicit(&usb_in_fill_lo, (int)fill, memory_order_relaxed); // while it plays
    if ((int)fill > atomic_load_explicit(&usb_in_fill_hi, memory_order_relaxed)) atomic_store_explicit(&usb_in_fill_hi, (int)fill, memory_order_relaxed);
    usb.waiting = 0;
    // The last period the ring has: faded out, and silence from the next until it is full again.
    int last = fill < frames * 2 + RD_TAPS;
    // Above the fill: read faster. The fill's error steers at once, and what it adds up to over
    // time is the clocks' difference, which is learnt (trim): the fill then comes back to target
    // whatever the difference. Steering by the error alone left the ring as far off the fill as
    // the clocks were apart: with a computer a few hundred ppm slow, close to empty, and each
    // late packet a gap.
    double err = (fill - target) / target;
    err = err > 1 ? 1 : err < -1 ? -1 : err;
    usb.trim += err * USB_LEARN;
    usb.trim = usb.trim > USB_STEER ? USB_STEER : usb.trim < -USB_STEER ? -USB_STEER : usb.trim;
    double want = 1.0 + err * USB_STEER + usb.trim;
    usb.ratio += (want - usb.ratio) * 0.01; // a slow glide: no audible wobble
    atomic_store_explicit(&usb_in_ppm, (int)(usb.trim * 1e6), memory_order_relaxed); // the clocks' difference, as learnt
    for (int i = 0; i < frames; i++) {
        float *f = &in[i * 2];
        rd_frame(usb.ring, usb.read, &f[0], &f[1]);
        usb.read += usb.ratio;
        if (resumed || last) {
            float k = (float)(last ? frames - 1 - i : i + 1) / (float)frames;
            f[0] *= k, f[1] *= k;
        }
    }
    if (last) {
        if (atomic_load_explicit(&usb.live, memory_order_relaxed)) atomic_fetch_add(&usb_in_gaps, 1u), atomic_fetch_add(&usb_in_starved, 1u);
        usb.waiting = 1, usb.ratio = 1.0 + usb.trim;
    }
}

// ---- USB audio out: the master mix to the computer, through the same gadget ----
//
// The gadget's playback stream is what the computer records. The audio thread copies each
// finished period (after Master FX, before the main volume: the phones mix) into a ring; this
// thread feeds the gadget from it on the computer's clock, reading a hair faster or slower to
// keep the ring half full, as the input does. With no computer recording, the ring simply
// runs on and nothing waits. The audio thread never touches the gadget.

static atomic_int outs_active; // the USB individual outs have the device (8 channels): USB Audio Out stands aside

static struct {
    atomic_int on, run, held, open; // held: USB mode has the port, so stay off it
    int fd, bytes;
    pthread_t thread;
    int started;
    float ring[USB_RING * 2];
    atomic_uint written; // frames the audio thread has put in, all told
    double read, ratio;
} usbo = {.fd = -1, .ratio = 1.0};

static void usbo_put(const float *mix, int frames) { // the audio thread: a period in, no waiting
    unsigned w = atomic_load_explicit(&usbo.written, memory_order_relaxed);
    for (int i = 0; i < frames; i++) {
        unsigned at = (w + (unsigned)i) & (USB_RING - 1);
        usbo.ring[at * 2] = mix[i * 2], usbo.ring[at * 2 + 1] = mix[i * 2 + 1];
    }
    atomic_store_explicit(&usbo.written, w + (unsigned)frames, memory_order_release);
}

static int usbo_open(void) {
    rd_init();
    int fd = usb_stream(0, 2, 256, 8, &usbo.bytes);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    usbo.fd = fd;
    unsigned w = atomic_load(&usbo.written);
    usbo.read = (double)w - USB_FILL < 0 ? 0 : (double)w - USB_FILL;
    usbo.ratio = 1.0;
    return 0;
}

static void usbo_close_fd(void) {
    if (usbo.fd < 0) return;
    ioctl(usbo.fd, SNDRV_PCM_IOCTL_DROP);
    close(usbo.fd);
    usbo.fd = -1;
    atomic_store(&usbo.open, 0);
}

// A period from the ring, steering its fill to USB_FILL (the reader here is the computer).
static void usbo_take(float *buf, int frames) {
    unsigned w = atomic_load_explicit(&usbo.written, memory_order_acquire);
    double fill = (double)w - usbo.read;
    if (fill < frames + RD_TAPS || fill > USB_RING - frames * 2) { // starved or overrun: start again at the fill
        memset(buf, 0, (size_t)frames * 2 * sizeof *buf);
        usbo.read = (double)w - USB_FILL < 0 ? 0 : (double)w - USB_FILL;
        usbo.ratio = 1.0;
        return;
    }
    double err = (fill - USB_FILL) / USB_FILL; // above: read faster
    double want = 1.0 + (err > 1 ? 1 : err < -1 ? -1 : err) * 0.0005;
    usbo.ratio += (want - usbo.ratio) * 0.01;
    for (int i = 0; i < frames; i++) {
        rd_frame(usbo.ring, usbo.read, &buf[i * 2], &buf[i * 2 + 1]);
        usbo.read += usbo.ratio;
    }
}

static void *usbo_thread(void *arg) {
    (void)arg;
    float f[256 * 2];
    unsigned char raw[256 * 2 * 4];
    int was_silent = 1;
    while (atomic_load(&usbo.run)) {
        if (atomic_load(&usbo.held) || atomic_load(&outs_active)) { // USB mode, or the outs have it
            usbo_close_fd();
            nap_ms(200);
            continue;
        }
        // USB Audio Out OFF: the stream to the computer is still fed, with silence. Left unfed,
        // the audio an iPhone sent here had a 0.2 s silence every 2.7 s, 8% of it (recorded on the
        // device as it arrived, 2026-12), and feeding it cured that. The 8% is 1 - 44.1/48: the
        // kernel's USB audio device sends an unfed stream at its largest packet, 6 frames each
        // 125 us, 48000 a second; its two directions share one clock, and an Apple host goes by
        // the stream it receives. (The packets themselves were not looked at.)
        int silent = !atomic_load(&usbo.on);
        if (usbo.fd < 0) atomic_store(&usbo.open, 1); // before trying, so USB mode waits for it either way
        if (usbo.fd < 0 && atomic_load(&usbo.held)) { // USB mode came in between
            atomic_store(&usbo.open, 0);
            continue;
        }
        if (usbo.fd < 0 && usbo_open() != 0) { // no computer, or the gadget away (USB mode): later
            atomic_store(&usbo.open, 0);
            nap_ms(1000);
            continue;
        }
        struct pollfd p = {.fd = usbo.fd, .events = POLLOUT};
        if (poll(&p, 1, 100) <= 0) { // the computer is not taking any: keep the ring's read up to date
            unsigned w = atomic_load(&usbo.written);
            if ((double)w - usbo.read > USB_RING / 2) usbo.read = (double)w - USB_FILL;
            continue;
        }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (ioctl(usbo.fd, SNDRV_PCM_IOCTL_PREPARE) != 0) usbo_close_fd();
            continue;
        }
        if (silent) {
            memset(f, 0, sizeof f);
        } else {
            if (was_silent) { // switched on: from the fill behind what the audio thread has put in
                unsigned w = atomic_load(&usbo.written);
                usbo.read = (double)w - USB_FILL < 0 ? 0 : (double)w - USB_FILL, usbo.ratio = 1.0;
            }
            usbo_take(f, 256);
        }
        was_silent = silent;
        for (int i = 0; i < 256 * 2; i++) {
            float x = f[i] > 1.0f ? 1.0f : f[i] < -1.0f ? -1.0f : f[i];
            int32_t a = (int32_t)(x * 2147483392.0f);
            unsigned char *d = raw + i * usbo.bytes;
            if (usbo.bytes == 2) d[0] = (unsigned char)(a >> 16), d[1] = (unsigned char)(a >> 24);
            else if (usbo.bytes == 3) d[0] = (unsigned char)(a >> 8), d[1] = (unsigned char)(a >> 16), d[2] = (unsigned char)(a >> 24);
            else d[0] = (unsigned char)a, d[1] = (unsigned char)(a >> 8), d[2] = (unsigned char)(a >> 16), d[3] = (unsigned char)(a >> 24);
        }
        struct snd_xferi x = {.buf = raw, .frames = 256};
        if (ioctl(usbo.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) != 0) {
            if (errno == EPIPE) ioctl(usbo.fd, SNDRV_PCM_IOCTL_PREPARE), atomic_fetch_add(&usb_out_gaps, 1u); // the computer fell behind: go on
            else if (errno != EAGAIN && errno != EINTR) usbo_close_fd();  // the gadget went: open it again later
            else nap_ms(1); // real time: never spin
        }
    }
    usbo_close_fd();
    return 0;
}

void alsa_out_set_usb_out(int on) {
    atomic_store(&usbo.on, on != 0);
    if (!usbo.started) { // the thread starts the first time, and then follows the switch
        atomic_store(&usbo.run, 1);
        if (start_usb_thread(&usbo.thread, usbo_thread) == 0) usbo.started = 1;
    }
}

// ---- USB individual outs: eight channels to the computer ----
//
// The stock USB audio device with 8 channels (usbmode_outs sets it so): the engine's outputs, the
// main mix on 1-2 in place of outputs 1-2 when the layout says so (as USB Audio Out takes it).
// As USB Audio Out: the audio thread puts each period's eight channels into a ring; this thread
// feeds the device on the computer's clock, steering the ring's fill. Its periods are short: the
// gadget takes at most a page (4096 bytes) a period, 128 frames of eight 32-bit channels. While
// it is on, USB Audio Out's stereo stream stands aside (the device is no longer stereo).
#define OUTS_CH ENGINE_OUTS
#define OUTS_PERIOD 128

static struct {
    atomic_int on, run, mix; // mix: the main mix on channels 1-2
    int fd, bytes, started;
    pthread_t thread;
    float ring[USB_RING * OUTS_CH];
    atomic_uint written;
    double read, ratio;
    // For the log: the card open (-1 none), frames the computer has taken, write errors, and the
    // loudest each channel has been since last asked.
    atomic_int card, errors;
    atomic_long taken;
    _Atomic float peak[OUTS_CH];
} usbx = {.fd = -1, .ratio = 1.0, .card = -1};

static void usbx_put(const struct engine *e, const float *mix, int frames) { // the audio thread
    unsigned w = atomic_load_explicit(&usbx.written, memory_order_relaxed);
    int with_mix = atomic_load_explicit(&usbx.mix, memory_order_relaxed), mc = (with_mix - 1) * 2; // its pair's first channel
    for (int i = 0; i < frames; i++) {
        float *d = &usbx.ring[((w + (unsigned)i) & (USB_RING - 1)) * OUTS_CH];
        for (int c = 0; c < OUTS_CH; c++) d[c] = e->outs[c][i];
        if (with_mix > 0 && mc + 1 < OUTS_CH) d[mc] = mix[i * 2], d[mc + 1] = mix[i * 2 + 1];
    }
    for (int c = 0; c < OUTS_CH; c++) {
        float m = atomic_load_explicit(&usbx.peak[c], memory_order_relaxed);
        for (int i = 0; i < frames; i++) m = fabsf(e->outs[c][i]) > m ? fabsf(e->outs[c][i]) : m;
        atomic_store_explicit(&usbx.peak[c], m, memory_order_relaxed);
    }
    atomic_store_explicit(&usbx.written, w + (unsigned)frames, memory_order_release);
}

static void usbx_close_fd(void) {
    if (usbx.fd < 0) return;
    ioctl(usbx.fd, SNDRV_PCM_IOCTL_DROP);
    close(usbx.fd);
    usbx.fd = -1;
    atomic_store(&usbx.card, -1);
}

static void usbx_take(float *buf, int frames) {
    unsigned w = atomic_load_explicit(&usbx.written, memory_order_acquire);
    double fill = (double)w - usbx.read;
    if (fill < frames + RD_TAPS || fill > USB_RING - frames * 2) {
        memset(buf, 0, (size_t)frames * OUTS_CH * sizeof *buf);
        usbx.read = (double)w - USB_FILL < 0 ? 0 : (double)w - USB_FILL;
        usbx.ratio = 1.0;
        return;
    }
    double err = (fill - USB_FILL) / USB_FILL;
    double want = 1.0 + (err > 1 ? 1 : err < -1 ? -1 : err) * 0.0005;
    usbx.ratio += (want - usbx.ratio) * 0.01;
    for (int i = 0; i < frames; i++) { // (the sinc reader, rd_tab, on every channel)
        unsigned a = (unsigned)usbx.read;
        double pf = (usbx.read - floor(usbx.read)) * RD_PHASES;
        int pi = (int)pf;
        float u = (float)(pf - pi), acc[OUTS_CH] = {0};
        for (int k = 0; k < RD_TAPS; k++) {
            float c = rd_tab[pi][k] + u * (rd_tab[pi + 1][k] - rd_tab[pi][k]);
            const float *f = &usbx.ring[((a - (RD_TAPS / 2 - 1) + (unsigned)k) & (USB_RING - 1)) * OUTS_CH];
            for (int ch = 0; ch < OUTS_CH; ch++) acc[ch] += c * f[ch];
        }
        for (int ch = 0; ch < OUTS_CH; ch++) buf[i * OUTS_CH + ch] = acc[ch];
        usbx.read += usbx.ratio;
    }
}

static void *usbx_thread(void *arg) {
    (void)arg;
    float f[OUTS_PERIOD * OUTS_CH];
    unsigned char raw[OUTS_PERIOD * OUTS_CH * 4];
    while (atomic_load(&usbx.run)) {
        if (!atomic_load(&usbx.on) || atomic_load(&usbo.held)) { // off, or the port's being changed
            usbx_close_fd();
            nap_ms(200);
            continue;
        }
        if (usbx.fd < 0) {
            int fd = usb_stream(0, OUTS_CH, OUTS_PERIOD, 8, &usbx.bytes), card = usb_stream_card;
            if (fd < 0) {
                nap_ms(1000); // the outs' device not up yet, or no computer
                continue;
            }
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            usbx.fd = fd;
            atomic_store(&usbx.card, card);
            unsigned w = atomic_load(&usbx.written);
            usbx.read = (double)w - USB_FILL < 0 ? 0 : (double)w - USB_FILL;
            usbx.ratio = 1.0;
        }
        struct pollfd p = {.fd = usbx.fd, .events = POLLOUT};
        if (poll(&p, 1, 100) <= 0) {
            unsigned w = atomic_load(&usbx.written);
            if ((double)w - usbx.read > USB_RING / 2) usbx.read = (double)w - USB_FILL;
            continue;
        }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (ioctl(usbx.fd, SNDRV_PCM_IOCTL_PREPARE) != 0) usbx_close_fd();
            continue;
        }
        usbx_take(f, OUTS_PERIOD);
        for (int i = 0; i < OUTS_PERIOD * OUTS_CH; i++) {
            float x = f[i] > 1.0f ? 1.0f : f[i] < -1.0f ? -1.0f : f[i];
            int32_t a = (int32_t)(x * 2147483392.0f);
            unsigned char *d = raw + i * usbx.bytes;
            if (usbx.bytes == 2) d[0] = (unsigned char)(a >> 16), d[1] = (unsigned char)(a >> 24);
            else if (usbx.bytes == 3) d[0] = (unsigned char)(a >> 8), d[1] = (unsigned char)(a >> 16), d[2] = (unsigned char)(a >> 24);
            else d[0] = (unsigned char)a, d[1] = (unsigned char)(a >> 8), d[2] = (unsigned char)(a >> 16), d[3] = (unsigned char)(a >> 24);
        }
        struct snd_xferi x = {.buf = raw, .frames = OUTS_PERIOD};
        if (ioctl(usbx.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) != 0) {
            if (errno != EAGAIN) atomic_fetch_add(&usbx.errors, 1);
            if (errno == EPIPE) ioctl(usbx.fd, SNDRV_PCM_IOCTL_PREPARE), atomic_fetch_add(&usb_out_gaps, 1u);
            else if (errno != EAGAIN && errno != EINTR) usbx_close_fd();
            else nap_ms(1); // real time: never spin
        } else {
            atomic_fetch_add(&usbx.taken, (long)x.result);
        }
    }
    usbx_close_fd();
    return 0;
}

void alsa_out_outs_status(char *b, size_t n) {
    char pk[OUTS_CH * 6 + 1];
    size_t u = 0;
    for (int c = 0; c < OUTS_CH; c++) {
        float m = atomic_exchange(&usbx.peak[c], 0.0f);
        u += (size_t)snprintf(pk + u, sizeof pk - u, " %.2f", m);
    }
    snprintf(b, n, "USB outs: %s, card %d, %ld frames taken, %d errors; peaks%s", atomic_load(&usbx.on) ? "on" : "off",
             atomic_load(&usbx.card), atomic_load(&usbx.taken), atomic_load(&usbx.errors), pk);
}

void alsa_out_set_outs_mix(int mix) {
    atomic_store(&usbx.mix, mix < 0 ? 0 : mix > 4 ? 4 : mix); // 0 no mix, else its pair: 1 (1-2) .. 4 (7-8)
}

void alsa_out_set_usb_outs(int on) {
    rd_init();
    atomic_store(&usbx.on, on != 0);
    atomic_store(&outs_active, on != 0);
    if (!usbx.started) {
        atomic_store(&usbx.run, 1);
        if (start_usb_thread(&usbx.thread, usbx_thread) == 0) usbx.started = 1;
    }
}

static void *audio_thread(void *arg) {
    (void)arg;
    flush_denormals();
    float mix[MAX_PERIOD * 2], in[MAX_PERIOD * 2];
    int32_t pcm[MAX_PERIOD * MAX_CHANNELS], raw[MAX_PERIOD * MAX_CHANNELS];
    float gain = atomic_load(out.main_gain);
    long started = 0; // frames played since the start, up to the end of the fade-in
    while (!atomic_load_explicit(&out.stop, memory_order_relaxed)) {
        int have_input = 0, resample = out.rec && atomic_load_explicit(&out.rec->source, memory_order_relaxed);
        long long clock = atomic_load(&out.engine->clock);
        int from_usb = atomic_load_explicit(&usb.live, memory_order_relaxed);
        if (out.in_fd >= 0) { // the input and output share the codec's clock, so this paces both
            if (read_input(raw, in) == 0) {
                have_input = 1;
                if (from_usb) usb_take(in, out.period); // the computer's audio instead of the jacks
                else if (out.rec->fx && atomic_load_explicit(&out.rec->fx->inst, memory_order_relaxed))
                    fx_instrument(out.rec->fx, in, out.period); // a guitar or bass straight in: mono, levelled
                // Input Effects: the input as heard through Input Thru and as recorded.
                struct fx_chain *fx = out.rec->fx;
                if (fx && atomic_load_explicit(&fx->on, memory_order_relaxed)) fx_chain_process(fx, in, out.period);
                if (!resample) recorder_input(out.rec, in, out.period, clock);
            } else {
                close(out.in_fd);
                out.in_fd = -1;
                atomic_store(&out.rec->present, 0);
            }
        }
        engine_render(out.engine, mix, out.period);
        // Resample: the main output as it leaves the engine (Input Effects already on the input,
        // master FX will come after), without the input passing through.
        // Input Thru: the mic only to headphones or the line out, never the speaker (feedback).
        // While resampling, muted unless Resample's Input Thru says RECORD, when it goes in.
        int state = out.rec ? atomic_load_explicit(&out.rec->state, memory_order_relaxed) : REC_IDLE;
        int taking = resample && (state == REC_ARMED || state == REC_RECORDING);
        int thru = have_input && atomic_load_explicit(&out.rec->thru, memory_order_relaxed) &&
                   !(atomic_load_explicit(&mic_live, memory_order_relaxed) && atomic_load_explicit(&speaker_live, memory_order_relaxed)) &&
                   !(taking && !atomic_load_explicit(&out.rec->thru_resample, memory_order_relaxed));
        // The computer's own audio (Input USB) through Input Thru is heard on the phones and line out,
        // but never sent back to the computer on USB Audio Out (a loop, or the track twice). It joins
        // the mix after Master FX and the USB tap; the jacks and the mic join before, as always.
        int thru_after = thru && from_usb && atomic_load_explicit(&usbo.on, memory_order_relaxed);
        if (thru && !thru_after)
            for (int i = 0; i < out.period * 2; i++) mix[i] += in[i];
        if (resample && thru_after) { // Resample still takes the input as Input Thru says
            float both[MAX_PERIOD * 2];
            for (int i = 0; i < out.period * 2; i++) both[i] = mix[i] + in[i];
            recorder_input(out.rec, both, out.period, clock);
        } else if (resample) {
            recorder_input(out.rec, mix, out.period, clock);
        }
        if (out.master) master_process(out.master, mix, out.period); // last: never resampled
        if (atomic_load_explicit(&usbo.on, memory_order_relaxed)) usbo_put(mix, out.period); // to the computer, before the volume
        if (atomic_load_explicit(&usbx.on, memory_order_relaxed) && atomic_load_explicit(&out.engine->outs_on, memory_order_relaxed))
            usbx_put(out.engine, mix, out.period); // the individual outs as the engine left them; the mix as USB Audio Out
        if (thru_after)
            for (int i = 0; i < out.period * 2; i++) mix[i] += in[i];
        float target = atomic_load_explicit(out.main_gain, memory_order_relaxed);
        float step = (target - gain) / (float)out.period;
        for (int i = 0; i < out.period; i++) {
            gain += step;
            float l = mix[i * 2], r = mix[i * 2 + 1];
            if (started < START_HOLD + START_FADE) { // the start-up hold and fade-in, on every output
                float k = started < START_HOLD ? 0.0f : (float)(started - START_HOLD) / START_FADE;
                k *= k; // slow at first
                l *= k, r *= k;
                if (++started == START_HOLD) atomic_store(&out.settled, 1);
            }
            int32_t *f = pcm + i * out.channels;
            f[0] = to_s32(l * gain);
            f[1] = to_s32(r * gain);
            // Channels 3-4 are the phones mix. Their level is not set by the main knob.
            if (out.channels == 4) {
                f[2] = to_s32(l);
                f[3] = to_s32(r);
            }
        }
        gain = target;
        if (write_frames(pcm, out.period) != 0) break;
    }
    return 0;
}

// USB mode: the USB audio streams closed, in and out, so the port can become a USB drive.
void alsa_out_usb_release(void) {
    atomic_store(&usbo.held, 1);
    usb_close();
    for (int i = 0; i < 100 && atomic_load(&usbo.open); i++) nap_ms(10); // its thread closes it within 200 ms
}

// And back: the input as chosen, and USB Audio Out as it was.
void alsa_out_usb_restore(int input_src) {
    atomic_store(&usbo.held, 0);
    alsa_out_set_input(input_src);
}

void alsa_out_set_master(struct master *m) {
    out.master = m;
}

static void start_thread(void) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param param = {.sched_priority = RT_PRIORITY};
    pthread_attr_setschedparam(&attr, &param);
    int rc = pthread_create(&out.thread, &attr, audio_thread, 0);
    pthread_attr_destroy(&attr);
    if (rc != 0) pthread_create(&out.thread, 0, audio_thread, 0);
}

// The speaker amp stays off until something sets this mixer switch. The stock app does it
// at startup, so a program that replaces the stock app has to do it as well.
static struct {
    int fd, speaker;
    int have_speaker, have_headphones, have_line, have_mic, have_trs, have_volume, volume_up, ramp; // ramp: the codec volume on its way back up at start-up
    struct snd_ctl_elem_id speaker_id, headphones_id, line_id, mic_id, trs_id, volume_id;
} mixer = {.fd = -1, .speaker = -1};

static void mixer_open(int card) {
    char path[32];
    snprintf(path, sizeof path, "/dev/snd/controlC%d", card);
    mixer.fd = open(path, O_RDWR | O_CLOEXEC);
    if (mixer.fd < 0) return;
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof list);
    if (ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) != 0 || list.count == 0) return;
    struct snd_ctl_elem_id *ids = calloc(list.count, sizeof *ids);
    if (!ids) return;
    list.space = list.count;
    list.pids = ids;
    if (ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) == 0) {
        for (unsigned i = 0; i < list.used; i++) {
            const char *name = (const char *)ids[i].name;
            if (strcmp(name, "Builtin Speaker Switch") == 0) mixer.speaker_id = ids[i], mixer.have_speaker = 1;
            if (strcmp(name, "Headphones Jack") == 0) mixer.headphones_id = ids[i], mixer.have_headphones = 1;
            if (strcmp(name, "Line Out Jack") == 0) mixer.line_id = ids[i], mixer.have_line = 1;
            if (strcmp(name, "Builtin Microphone Switch") == 0) mixer.mic_id = ids[i], mixer.have_mic = 1;
            if (strcmp(name, "TRS Switch") == 0) mixer.trs_id = ids[i], mixer.have_trs = 1;
            if (strcmp(name, "Playback Volume") == 0) mixer.volume_id = ids[i], mixer.have_volume = 1;
        }
    }
    free(ids);
}

static int mixer_read(const struct snd_ctl_elem_id *id) {
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = *id;
    if (ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_READ, &v) != 0) return 0;
    return v.value.integer.value[0] != 0;
}

static void mixer_write_speaker(int on) {
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = mixer.speaker_id;
    v.value.integer.value[0] = on;
    if (ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v) == 0) {
        mixer.speaker = on;
        atomic_store(&speaker_live, on);
    }
}

// The codec's own output level (0-255, both sides). It glides to a new level by itself, so
// changing it does not click.
static void mixer_write_volume(int level) {
    if (mixer.fd < 0 || !mixer.have_volume) return;
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = mixer.volume_id;
    v.value.integer.value[0] = v.value.integer.value[1] = level;
    ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v);
}

int alsa_out_codec_volume(int level) {
    int card = find_card();
    if (card < 0) return -1;
    mixer_open(card);
    int ok = mixer.fd >= 0 && mixer.have_volume;
    mixer_write_volume(level);
    if (mixer.fd >= 0) close(mixer.fd);
    mixer.fd = -1;
    return ok ? 0 : -1;
}

static void mixer_write(const struct snd_ctl_elem_id *id, int on) {
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = *id;
    v.value.integer.value[0] = on;
    ioctl(mixer.fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v);
}

int alsa_out_set_input(int src) {
    int mic = src == INPUT_MIC, rc = 0; // INST is the line jack, as LINE
    atomic_store(&mic_live, mic);
    if (src == INPUT_USB) { // the computer's audio; the jacks stay on the line input, unheard
        rc = usb_open();
        atomic_store(&usb.live, rc == 0);
    } else {
        usb_close();
    }
    if (mixer.fd < 0) return rc;
    // One or the other, never both: the switch being turned off goes first.
    if (mic) {
        if (mixer.have_trs) mixer_write(&mixer.trs_id, 0);
        if (mixer.have_mic) mixer_write(&mixer.mic_id, 1);
    } else {
        if (mixer.have_mic) mixer_write(&mixer.mic_id, 0);
        if (mixer.have_trs) mixer_write(&mixer.trs_id, 1);
    }
    return rc;
}

void alsa_out_speaker_update(void) {
    if (mixer.fd < 0 || !mixer.have_speaker) return;
    if (!atomic_load(&out.settled)) return; // start-up: the amp is left as it is until the codec has played silence
    if (!mixer.volume_up) { // the start script turned the codec down: back up a step a frame (about 0.5 s), not at once
        mixer.ramp = mixer.ramp + 8 > 255 ? 255 : mixer.ramp + 8;
        mixer_write_volume(mixer.ramp);
        if (mixer.ramp < 255) return; // the amp after the codec is up
        mixer.volume_up = 1;
    }
    int plugged = (mixer.have_headphones && mixer_read(&mixer.headphones_id))
               || (mixer.have_line && mixer_read(&mixer.line_id));
    if (mixer.speaker != !plugged) mixer_write_speaker(!plugged);
}

int alsa_out_start(struct engine *e, _Atomic float *main_gain, struct recorder *rec, char *status, size_t status_len) {
    int card = find_card();
    if (card < 0) {
        snprintf(status, status_len, "no sound card at " SOUND_LINK);
        return -1;
    }
    out.fd = open_pcm(card, 0);
    if (out.fd < 0) {
        snprintf(status, status_len, "open card %d: %s", card, strerror(errno));
        return -1;
    }
    // The first entry is what the stock app opens on this hardware.
    static const int tries[][3] = {
        {2, 128, 3}, {2, 128, 4}, {2, 256, 3}, {2, 512, 3},
    };
    int ok = 0, err = 0;
    for (size_t i = 0; i < sizeof tries / sizeof tries[0] && !ok; i++) {
        if (configure(out.fd, tries[i][0], tries[i][1], tries[i][2], 0) == 0) {
            out.channels = tries[i][0];
            out.period = tries[i][1];
            snprintf(status, status_len, "card %d, %d Hz, S32, %d ch, %d x %d", card, RATE, tries[i][0], tries[i][1],
                     tries[i][2]);
            ok = 1;
        } else {
            err = errno;
            ioctl(out.fd, SNDRV_PCM_IOCTL_HW_FREE);
        }
    }
    if (!ok) {
        snprintf(status, status_len, "configure card %d: %s", card, strerror(err));
        close(out.fd);
        out.fd = -1;
        return -1;
    }
    mixer_open(card);
    // The amp as the stock app left it: switching it off and on again would click.
    if (mixer.fd >= 0 && mixer.have_speaker) mixer.speaker = mixer_read(&mixer.speaker_id), atomic_store(&speaker_live, mixer.speaker);
    // The input, at the output's rate and period. Two channels if it allows, else four.
    out.rec = rec;
    if (rec) {
        out.in_fd = open_pcm(card, 1);
        static const int in_channels[] = {2, 4};
        for (size_t i = 0; i < 2 && out.in_fd >= 0 && !out.in_channels; i++) {
            if (configure(out.in_fd, in_channels[i], out.period, 4, 1) == 0) out.in_channels = in_channels[i];
            else ioctl(out.in_fd, SNDRV_PCM_IOCTL_HW_FREE);
        }
        if (out.in_fd >= 0 && !out.in_channels) {
            close(out.in_fd);
            out.in_fd = -1;
        }
        atomic_store(&rec->present, out.in_fd >= 0);
        // Output to input: the periods queued to play, the period being read, and the converters.
        rec->latency = out.period * 3 + 40;
        size_t used = strlen(status);
        snprintf(status + used, status_len - used, ", input %s", out.in_fd >= 0 ? (out.in_channels == 2 ? "2 ch" : "4 ch") : "none");
    }
    size_t used = strlen(status);
    snprintf(status + used, status_len - used, ", speaker %s",
             !mixer.have_speaker ? "switch missing" : mixer.speaker < 0 ? "failed" : mixer.speaker ? "on" : "off");
    out.engine = e;
    out.main_gain = main_gain;
    atomic_store(&out.settled, 0);
    atomic_store(&out.stop, 0);
    start_thread();
    return 0;
}

void alsa_out_stop(void) {
    usb_close();
    if (out.fd < 0) return;
    atomic_store(&out.stop, 1);
    pthread_join(out.thread, 0);
    ioctl(out.fd, SNDRV_PCM_IOCTL_DROP);
    close(out.fd);
    out.fd = -1;
    if (out.in_fd >= 0) {
        ioctl(out.in_fd, SNDRV_PCM_IOCTL_DROP);
        close(out.in_fd);
        out.in_fd = -1;
    }
    if (mixer.fd >= 0) {
        if (mixer.have_speaker) mixer_write_speaker(0);
        close(mixer.fd);
        mixer.fd = -1;
    }
}

int alsa_out_speaker_on(void) {
    return mixer.fd >= 0 && mixer.have_speaker ? mixer.speaker : -1;
}

unsigned alsa_out_xruns(void) {
    return atomic_load(&out.xruns);
}
