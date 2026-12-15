// Offline rendering. One private sequencer and engine per output, one block of PCM at a time.
#include "os.h"
#include "wav.h"
#include <stdlib.h>
#include <string.h>

static void export_mix(struct engine *e, const struct seq_sequence *seq, int mix, int routing) {
    // Bus history belongs to this render. Never copy a live audio buffer into a file.
    int bus = 0;
    for (int t = 0; t < SEQ_TRACKS; t++) {
        const struct seq_track *k = &seq->track[t];
        if (k->eq.on && (k->eq.lg || k->eq.mg || k->eq.hg) && bus < ENGINE_BUSES) {
            e->bus[bus].track = t + 1;
            eq_coeffs(&k->eq, e->bus[bus].c);
            memset(e->bus[bus].z, 0, sizeof e->bus[bus].z);
            bus++;
        }
        if (mix)
            for (int i = 0; i < ENGINE_SENDS; i++)
                e->send[t + 1][i] = routing == ROUTE_RACK && i >= RACK_BUSES ? 0 : k->send[i] / 100.0f;
    }
    while (bus < ENGINE_BUSES) e->bus[bus++].track = 0;
}

// One render of the sequence (or song) into a WAV: one track alone (track >= 0, no Master FX),
// or the whole mix with the Track FX and the Master FX. Ends 2 s after the music.
int export_render(struct os *s, struct seq *source, int song, int which, int track, int mono, const char *path, atomic_long *frames) {
    struct engine *e = calloc(1, sizeof *e);
    struct seq *q = seq_snapshot(source, song >= 0 ? -1 : which);
    struct master *m = calloc(1, sizeof *m);
    long n = 0;
    int rc = -1;
    struct fx_chain c;
    memset(&c, 0, sizeof c);
    struct fx_inserts *ic = calloc(1, sizeof *ic); // the insert effects, fresh, as set now
    struct fx_rack *rk = calloc(1, sizeof *rk);
    if (!e || !q || !m || !ic) goto done;
    engine_init(e);
    engine_copy_reader(e, s->engine); // sounds read as they are heard: the same reader, the same machine
    os_export_pads(s, e);
    if (fx_inserts_init(ic) != 0) goto done;
    {
        for (int i = 0; i < FX_INSERTS; i++) {
            atomic_store(&ic->track[i], atomic_load(&s->ins.track[i])), atomic_store(&ic->pos[i], atomic_load(&s->ins.pos[i]));
            atomic_store(&ic->type[i], atomic_load(&s->ins.type[i]));
            for (int k = 0; k < FX_PARAMS; k++) atomic_store(&ic->p[i][k], atomic_load(&s->ins.p[i][k]));
        }
        atomic_store(&ic->bpm10, atomic_load(&s->ins.bpm10));
        inserts_route(e, ic);
        e->insert_hook = fx_insert_hook, e->insert_ctx = ic;
    }
    q->count_in = 0, q->metronome = METRO_OFF, q->midi_off = 1, q->next = -1;
    for (int i = 0; i < SEQ_COUNT; i++) {
        q->sequence[i].loop_bar = 0;
        if (track < 0) continue;
        // Other tracks can solo, mute pads or automate a shared program. Keep those
        // events and the initial mix state, but never trigger another track's notes.
        for (int t = 0; t < SEQ_TRACKS; t++) {
            if (t == track) continue;
            struct seq_track *k = &q->sequence[i].track[t];
            k->count = 0;
            int kept = 0;
            for (int a = 0; a < k->nauto; a++)
                if (k->autos[a].param != AUTO_TMUTE) k->autos[kept++] = k->autos[a];
            k->nauto = kept;
        }
    }
    e->hook = seq_audio_block, e->hook_ctx = q;
    if (track < 0) { // the mix: its sends and Track FX, then Master FX
        if (fx_chain_init(&c) != 0) goto done;
        for (int i = 0; i < FX_SLOTS; i++) {
            atomic_store(&c.type[i], atomic_load(&s->fx.type[i]));
            for (int k = 0; k < FX_PARAMS; k++) atomic_store(&c.p[i][k], atomic_load(&s->fx.p[i][k]));
        }
        atomic_store(&c.mode, atomic_load(&s->fx.mode));
        atomic_store(&c.on, atomic_load(&s->fx.on));
        atomic_store(&c.bpm10, atomic_load(&s->fx.bpm10));
        atomic_store(&e->sends_on, atomic_load(&s->engine->sends_on));
        atomic_store(&e->pad_sends, atomic_load(&s->engine->pad_sends));
        atomic_store(&e->fx_pad, atomic_load(&s->engine->fx_pad));
        e->fx_hook = fx_engine_hook, e->fx_ctx = &c;
        if (!rk || fx_rack_init(rk) != 0) goto done;
        fx_rack_copy(rk, &s->rack), c.rack = rk; // the FX Rack's buses, fresh
        master_init(m);
        char line[256];
        master_save_line(&s->master, line, sizeof line);
        master_load_line(m, line);
    }
    if (song >= 0) seq_song_play(q, song, 0);
    else q->current = which, seq_play(q, 1);
    struct wav_writer writer;
    if (wav_begin(&writer, path, mono ? 1 : 2, ENGINE_RATE, 24)) goto done;
    int tail = 0, ok = 1, last = -1;
    // Match live note-off timing. The sequencer releases voices at block boundaries.
    enum { BLOCK_FRAMES = 128 };
    float block[BLOCK_FRAMES * 2];
    while (tail < ENGINE_RATE * 2 && ok) {
        if (last != q->current) {
            last = q->current;
            export_mix(e, &q->sequence[last], track < 0, s->fx_routing);
        }
        engine_render(e, block, BLOCK_FRAMES);
        if (track < 0 && m->vfx) master_process(m, block, BLOCK_FRAMES);
        if (mono)
            for (int i = 0; i < BLOCK_FRAMES; i++) block[i] = 0.5f * (block[i * 2] + block[i * 2 + 1]);
        ok = wav_append(&writer, block, BLOCK_FRAMES) == 0;
        n += BLOCK_FRAMES;
        if (frames) atomic_store_explicit(frames, n, memory_order_relaxed);
        if (q->mode == SEQ_STOPPED) tail += BLOCK_FRAMES;
    }
    rc = wav_finish(&writer, ok);
done:
    if (c.slot[0])
        for (int i = 0; i < FX_SLOTS; i++) fx_free(c.slot[i]);
    if (ic) fx_inserts_free(ic), free(ic);
    if (rk) fx_rack_free(rk), free(rk);
    if (m && m->vfx) fx_free(m->vfx);
    free(m), seq_snapshot_free(q), free(e);
    return rc;
}
