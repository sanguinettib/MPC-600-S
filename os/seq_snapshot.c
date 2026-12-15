// Save and export own their events. No transport, live MIDI, hooks or mutexes are copied.
#include "seq.h"
#include <stdlib.h>
#include <string.h>

void seq_snapshot_free(struct seq *copy) {
    if (!copy) return;
    for (int i = 0; i < SEQ_COUNT; i++)
        for (int t = 0; t < SEQ_TRACKS; t++) {
            free(copy->sequence[i].track[t].notes);
            free(copy->sequence[i].track[t].autos);
        }
    pthread_mutex_destroy(&copy->lock);
    free(copy);
}

static int copy_track(struct seq_track *dst, const struct seq_track *src) {
    *dst = *src;
    dst->notes = NULL;
    dst->autos = NULL;
    dst->cap = src->count;
    dst->capauto = src->nauto;
    if (src->count) {
        size_t size = (size_t)src->count * sizeof *dst->notes;
        dst->notes = malloc(size);
        if (!dst->notes) return -1;
        memcpy(dst->notes, src->notes, size);
    }
    if (src->nauto) {
        size_t size = (size_t)src->nauto * sizeof *dst->autos;
        dst->autos = malloc(size);
        if (!dst->autos) return -1;
        memcpy(dst->autos, src->autos, size);
    }
    return 0;
}

struct seq *seq_snapshot(struct seq *source, int which) {
    struct seq *copy = calloc(1, sizeof *copy);
    if (!copy) return NULL;
    if (pthread_mutex_init(&copy->lock, NULL)) {
        free(copy);
        return NULL;
    }
    pthread_mutex_lock(&source->lock);
    copy->current = source->current;
    copy->track = source->track;
    copy->tc = source->tc;
    copy->swing = source->swing;
    copy->shift_later = source->shift_later;
    copy->shift_ticks = source->shift_ticks;
    copy->metronome = source->metronome;
    copy->click_rate = source->click_rate;
    copy->click_volume = source->click_volume;
    copy->count_in = source->count_in;
    copy->count_bars = source->count_bars;
    copy->count_wait = source->count_wait;
    copy->rep_rate = source->rep_rate;
    copy->arp = source->arp;
    copy->arp_pattern = source->arp_pattern;
    copy->res = source->res;
    copy->click_audio = source->click_audio;
    copy->click_loop = source->click_loop;
    copy->tempo_master = source->tempo_master;
    copy->master10 = source->master10;
    copy->mute_next = source->mute_next;
    memcpy(copy->song, source->song, sizeof copy->song);
    memcpy(copy->pad_mute, source->pad_mute, sizeof copy->pad_mute);
    memcpy(copy->pad_solo, source->pad_solo, sizeof copy->pad_solo);
    memcpy(copy->kit_s600, source->kit_s600, sizeof copy->kit_s600);
    for (int i = 0; i < SEQ_COUNT; i++) {
        if (which >= 0 && which != i) continue;
        const struct seq_sequence *src = &source->sequence[i];
        struct seq_sequence *dst = &copy->sequence[i];
        memcpy(dst->name, src->name, sizeof dst->name);
        dst->bars = src->bars, dst->sig_num = src->sig_num, dst->sig_den = src->sig_den;
        dst->tempo10 = src->tempo10, dst->loop_bar = src->loop_bar;
        for (int t = 0; t < SEQ_TRACKS; t++)
            if (copy_track(&dst->track[t], &src->track[t])) {
                pthread_mutex_unlock(&source->lock);
                seq_snapshot_free(copy);
                return NULL;
            }
    }
    pthread_mutex_unlock(&source->lock);
    return copy;
}
