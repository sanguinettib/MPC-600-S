// The sound card and its controls, for the probes: finding the card, opening playback and capture
// together at a rate and period as the instrument does, and reading and writing mixer controls.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

#define SOUND_LINK "/dev/snd/by-path/platform-sound"

// ---- the card ----

static inline int find_card(void) {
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

static inline void nap_ms(int ms) {
    struct timespec t = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&t, 0);
}

static inline double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static inline int open_pcm(int card, int capture) {
    char path[32];
    snprintf(path, sizeof path, "/dev/snd/pcmC%dD0%c", card, capture ? 'c' : 'p');
    for (int i = 0; i < 50; i++) { // the stock app may still be closing it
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

static inline struct snd_mask *mask(struct snd_pcm_hw_params *hw, int param) {
    return &hw->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
}

static inline struct snd_interval *interval(struct snd_pcm_hw_params *hw, int param) {
    return &hw->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static inline void mask_only(struct snd_pcm_hw_params *hw, int param, unsigned value) {
    struct snd_mask *m = mask(hw, param);
    memset(m, 0, sizeof *m);
    m->bits[value >> 5] = 1u << (value & 31);
}

static inline void interval_only(struct snd_pcm_hw_params *hw, int param, unsigned value) {
    struct snd_interval *i = interval(hw, param);
    memset(i, 0, sizeof *i);
    i->min = i->max = value;
    i->integer = 1;
}

static inline void hw_any(struct snd_pcm_hw_params *hw) {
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

static inline int configure(int fd, int rate, int period, int periods, int capture, unsigned *got_rate) {
    struct snd_pcm_hw_params hw;
    hw_any(&hw);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_FORMAT, (unsigned)SNDRV_PCM_FORMAT_S32_LE);
    mask_only(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, (unsigned)SNDRV_PCM_SUBFORMAT_STD);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_RATE, (unsigned)rate);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, (unsigned)period);
    interval_only(&hw, SNDRV_PCM_HW_PARAM_PERIODS, (unsigned)periods);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) != 0) return -1;
    if (got_rate) *got_rate = interval(&hw, SNDRV_PCM_HW_PARAM_RATE)->min;

    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof sw);
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = (snd_pcm_uframes_t)period;
    sw.xfer_align = 1;
    sw.start_threshold = capture ? 1 : (snd_pcm_uframes_t)period * 2;
    sw.stop_threshold = (snd_pcm_uframes_t)period * (snd_pcm_uframes_t)periods;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) != 0) return -1;
    return ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
}

// Both streams at one rate and period, as the instrument opens them. 0, or -1 with *why set.
static inline int open_both(int card, int rate, int period, int *play, int *cap, char *why, size_t n) {
    *play = open_pcm(card, 0);
    if (*play < 0) {
        snprintf(why, n, "open playback: %s", strerror(errno));
        return -1;
    }
    unsigned got = 0;
    if (configure(*play, rate, period, 3, 0, &got) != 0) {
        int e = errno;
        ioctl(*play, SNDRV_PCM_IOCTL_HW_FREE);
        if (configure(*play, rate, period, 4, 0, &got) != 0) {
            snprintf(why, n, "playback: %s (3 periods: %s)", strerror(errno), strerror(e));
            close(*play);
            return -1;
        }
    }
    *cap = open_pcm(card, 1);
    if (*cap < 0) {
        snprintf(why, n, "open capture: %s", strerror(errno));
        close(*play);
        return -1;
    }
    if (configure(*cap, rate, period, 4, 1, &got) != 0) {
        snprintf(why, n, "capture: %s", strerror(errno));
        close(*cap);
        close(*play);
        return -1;
    }
    if (got != (unsigned)rate) {
        snprintf(why, n, "card chose %u Hz", got);
        close(*cap);
        close(*play);
        return -1;
    }
    return 0;
}

static inline void close_both(int play, int cap) {
    ioctl(play, SNDRV_PCM_IOCTL_DROP);
    ioctl(cap, SNDRV_PCM_IOCTL_DROP);
    ioctl(play, SNDRV_PCM_IOCTL_HW_FREE);
    ioctl(cap, SNDRV_PCM_IOCTL_HW_FREE);
    close(cap);
    close(play);
}

// ---- controls ----

static int ctl = -1;

static inline int ctl_find(const char *name, struct snd_ctl_elem_info *info) {
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof list);
    if (ctl < 0 || ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_LIST, &list) != 0 || !list.count) return -1;
    struct snd_ctl_elem_id *ids = calloc(list.count, sizeof *ids);
    if (!ids) return -1;
    list.space = list.count, list.pids = ids;
    int found = -1;
    if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_LIST, &list) == 0)
        for (unsigned i = 0; i < list.used && found < 0; i++)
            if (strcmp((const char *)ids[i].name, name) == 0) {
                memset(info, 0, sizeof *info);
                info->id = ids[i];
                if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_INFO, info) == 0) found = 0;
            }
    free(ids);
    return found;
}

// A control's first value (enum item, switch or number), or -1.
static inline long ctl_get(const char *name) {
    struct snd_ctl_elem_info info;
    if (ctl_find(name, &info) != 0) return -1;
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = info.id;
    if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_READ, &v) != 0) return -1;
    return info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED ? (long)v.value.enumerated.item[0] : v.value.integer.value[0];
}

static inline int ctl_set(const char *name, long value) {
    struct snd_ctl_elem_info info;
    if (value < 0 || ctl_find(name, &info) != 0) return -1;
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id = info.id;
    for (unsigned i = 0; i < info.count && i < 2; i++) {
        if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) v.value.enumerated.item[i] = (unsigned)value;
        else v.value.integer.value[i] = value;
    }
    return ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_WRITE, &v) < 0 ? -1 : 0;
}

static inline void ctl_print(const char *name) {
    struct snd_ctl_elem_info info;
    if (ctl_find(name, &info) != 0) {
        printf("  %-28s (not found)\n", name);
        return;
    }
    long v = ctl_get(name);
    if (info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        printf("  %-28s %ld\n", name, v);
        return;
    }
    printf("  %-28s %ld of:", name, v);
    for (unsigned i = 0; i < info.value.enumerated.items; i++) {
        struct snd_ctl_elem_info item = info;
        item.value.enumerated.item = i;
        if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_INFO, &item) == 0) printf(" %u='%s'", i, item.value.enumerated.name);
    }
    printf("\n");
}

