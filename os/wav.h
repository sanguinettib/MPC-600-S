// WAV reader. PCM 8, 16, 24, 32 bit and float 32. Mono or stereo; extra channels are dropped.
#pragma once
#include "engine.h"
#include <stddef.h>
#include <stdio.h>

// Parses a whole file held in memory. Returns NULL for anything it cannot read.
struct sample *wav_parse(const unsigned char *buf, size_t len);

struct sample *wav_load(const char *path);
struct sample *wav_load_project(const char *path); // rejects incomplete sample data

// Loads only the start of a file, at most max_bytes of it, for previewing.
struct sample *wav_load_start(const char *path, size_t max_bytes);

// Writes a WAV: bits 32 float, 24 or 16 PCM. 0, or -1.
int wav_save(const char *path, const struct sample *s, int bits);

// How far a save is, for a bar on the display. Between begin and end, the writers of sound files
// (wav_save, snd_save, the MPC project's) put each SAVE_CHUNK bytes on the card as they go and
// call show with the bytes there so far; without a begin they write as ever. `total` is the
// caller's count of the bytes to come.
#define SAVE_CHUNK (1 << 20)
void save_progress_begin(long long total, void (*show)(void *ctx, long long done, long long total), void *ctx);
void save_progress_end(void);
// For the writers: `bytes` more written to f; last: the file is whole.
int save_progress_wrote(FILE *f, long bytes, int last);

// Write to a unique sibling. Only a successful, synced close replaces the destination.
struct save_file {
    FILE *f;
    const char *path;
    char tmp[1024];
};
FILE *save_open(struct save_file *file, const char *path);
int save_close(struct save_file *file, int ok);

struct wav_writer {
    struct save_file file;
    int channels, rate, bits;
    uint32_t bytes;
};
int wav_begin(struct wav_writer *w, const char *path, int channels, int rate, int bits);
int wav_append(struct wav_writer *w, const float *samples, int frames);
int wav_finish(struct wav_writer *w, int ok);
