#include "wav.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WAV_MAX_BYTES (256u * 1024u * 1024u)

static uint32_t u16le(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t u32le(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static float read_value(const unsigned char *p, int bits, int is_float) {
    if (is_float) {
        float f;
        memcpy(&f, p, sizeof f);
        return isfinite(f) ? f : 0.0f; // (not a number, or infinite: silence)
    }
    switch (bits) {
    case 8:
        return ((float)p[0] - 128.0f) / 128.0f;
    case 16:
        return (float)(int16_t)u16le(p) / 32768.0f;
    case 24:
        return (float)(int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
    default:
        return (float)(int32_t)u32le(p) / 2147483648.0f;
    }
}

static struct sample *parse(const unsigned char *buf, size_t len, int strict) {
    if (!buf || len < 12 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) return 0;
    uint32_t format = 0, channels = 0, rate = 0, block = 0, bits = 0;
    const unsigned char *data = 0;
    size_t data_len = 0;
    for (size_t at = 12; at + 8 <= len;) {
        const unsigned char *id = buf + at;
        size_t size = u32le(buf + at + 4);
        const unsigned char *body = buf + at + 8;
        size_t room = len - at - 8;
        if (memcmp(id, "fmt ", 4) == 0) {
            if (size < 16 || room < size) return 0;
            format = u16le(body);
            channels = u16le(body + 2);
            rate = u32le(body + 4);
            block = u16le(body + 12);
            bits = u16le(body + 14);
            if (format == 0xfffe) {
                if (size < 26) return 0;
                format = u16le(body + 24);
            }
        } else if (memcmp(id, "data", 4) == 0) {
            if (strict && size > room) return NULL;
            data = body;
            data_len = size < room ? size : room; // a header that overstates its size is common
            break;
        }
        if (room < size) break;
        size_t step = size + (size & 1);
        if (step > len - at - 8) break;
        at += 8 + step;
    }
    if (!data || (format != 1 && format != 3) || channels < 1 || rate < 1 || rate > 192000) return 0;
    if (format == 3 && bits != 32) return 0;
    if (format == 1 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return 0;
    uint32_t bytes = bits / 8;
    if (block < bytes * channels) return 0;
    size_t frames = data_len / block;
    if (frames < 1 || frames > INT32_MAX / 2) return 0;
    int out_ch = channels >= 2 ? 2 : 1;
    struct sample *s = sample_new((int32_t)frames, out_ch, (int)rate);
    if (!s) return 0;
    for (size_t i = 0; i < frames; i++) {
        const unsigned char *frame = data + i * block;
        for (int c = 0; c < out_ch; c++)
            s->data[i * (size_t)out_ch + (size_t)c] = read_value(frame + (size_t)c * bytes, (int)bits, format == 3);
    }
    return s;
}

struct sample *wav_parse(const unsigned char *buf, size_t len) {
    return parse(buf, len, 0);
}

static struct sample *load_file(const char *path, size_t limit, int cut, int strict) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    struct sample *s = 0;
    unsigned char *buf = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long size = ftell(f);
        size_t want = size > 0 ? (size_t)size : 0;
        if (cut && want > limit) want = limit;
        if (want > 0 && want <= limit && fseek(f, 0, SEEK_SET) == 0) {
            buf = malloc(want);
            if (buf && fread(buf, 1, want, f) == want) s = parse(buf, want, strict);
        }
    }
    free(buf);
    fclose(f);
    return s;
}

struct sample *wav_load(const char *path) {
    return load_file(path, WAV_MAX_BYTES, 0, 0);
}

struct sample *wav_load_start(const char *path, size_t max_bytes) {
    return load_file(path, max_bytes, 1, 0);
}

// Native saves are float WAVs. Read their data straight into the new sample, including
// recordings larger than the general import buffer. Keep support for older WAV formats.
struct sample *wav_load_project(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char h[44];
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "RIFF", 4) ||
        memcmp(h + 8, "WAVEfmt ", 8) || u32le(h + 16) != 16 || u16le(h + 20) != 3 ||
        u16le(h + 34) != 32 || memcmp(h + 36, "data", 4)) {
        fclose(f);
        return load_file(path, WAV_MAX_BYTES, 0, 1);
    }
    unsigned ch = u16le(h + 22), rate = u32le(h + 24), bytes = u32le(h + 40);
    struct sample *x = NULL;
    if ((ch == 1 || ch == 2) && rate && rate <= 192000 && bytes && bytes % (4 * ch) == 0 &&
        u16le(h + 32) == 4 * ch && fseek(f, 0, SEEK_END) == 0 && ftell(f) >= 44L + bytes &&
        fseek(f, 44, SEEK_SET) == 0) {
        x = sample_new((int32_t)(bytes / (4 * ch)), (int)ch, (int)rate);
        if (x && fread(x->data, 1, bytes, f) != bytes) sample_free(x), x = NULL;
        if (x)
            for (size_t i = 0; i < bytes / 4; i++)
                if (!isfinite(x->data[i])) x->data[i] = 0;
    }
    fclose(f);
    return x;
}

static _Thread_local struct {
    void (*show)(void *ctx, long long done, long long total);
    void *ctx;
    long long done, total;
    long waiting; // written, not yet known to be on the card
} progress;

void save_progress_begin(long long total, void (*show)(void *ctx, long long done, long long total), void *ctx) {
    progress.show = show, progress.ctx = ctx, progress.total = total, progress.done = 0, progress.waiting = 0;
    if (show) show(ctx, 0, total);
}

void save_progress_end(void) {
    progress.show = 0;
}

int save_progress_wrote(FILE *f, long bytes, int last) {
    if (!progress.show) return 1;
    progress.waiting += bytes;
    if (progress.waiting < SAVE_CHUNK && !last) return 1;
    // Onto the card now: left to the system, the bar would be full long before the card had it all.
    if (fflush(f) != 0 || fsync(fileno(f)) != 0) return 0;
    progress.done += progress.waiting, progress.waiting = 0;
    progress.show(progress.ctx, progress.done, progress.total);
    return 1;
}

FILE *save_open(struct save_file *file, const char *path) {
    file->path = path;
    int n = snprintf(file->tmp, sizeof file->tmp, "%s.tmp.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof file->tmp) return NULL;
    int fd = mkstemp(file->tmp);
    if (fd < 0) return NULL;
    file->f = fdopen(fd, "wb");
    if (!file->f) close(fd), unlink(file->tmp);
    return file->f;
}

int save_close(struct save_file *file, int ok) {
    FILE *f = file->f;
    if (ok && (ferror(f) || fflush(f) != 0 || fsync(fileno(f)) != 0)) ok = 0;
    if (fclose(f) != 0) ok = 0;
    file->f = NULL;
    if (ok && rename(file->tmp, file->path) == 0) return 0;
    unlink(file->tmp);
    return -1;
}

int wav_begin(struct wav_writer *w, const char *path, int channels, int rate, int bits) {
    if (channels < 1 || channels > 2 || rate <= 0 || (bits != 16 && bits != 24 && bits != 32)) return -1;
    w->channels = channels, w->rate = rate, w->bits = bits, w->bytes = 0;
    FILE *f = save_open(&w->file, path);
    if (!f) return -1;
    unsigned char blank[44] = {0};
    return fwrite(blank, 1, 44, f) == 44 ? 0 : save_close(&w->file, 0);
}

int wav_finish(struct wav_writer *writer, int ok) {
    FILE *f = writer->file.f;
    if (!ok || fseek(f, 0, SEEK_SET) != 0) return save_close(&writer->file, 0);
    int bits = writer->bits, ch = writer->channels, bytes = bits / 8, fmt = bits == 32 ? 3 : 1;
    uint32_t data = writer->bytes;
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + data;
    memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16, memcpy(h + 16, &v, 4);
    uint16_t w = (uint16_t)fmt;
    memcpy(h + 20, &w, 2);
    w = (uint16_t)ch, memcpy(h + 22, &w, 2);
    v = (uint32_t)writer->rate, memcpy(h + 24, &v, 4);
    v = (uint32_t)writer->rate * ch * bytes, memcpy(h + 28, &v, 4);
    w = (uint16_t)(ch * bytes), memcpy(h + 32, &w, 2);
    w = (uint16_t)bits, memcpy(h + 34, &w, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);
    ok = fwrite(h, 1, 44, f) == 44 && save_progress_wrote(f, 0, 1);
    return save_close(&writer->file, ok);
}

int wav_append(struct wav_writer *w, const float *samples, int frames) {
    FILE *f = w->file.f;
    int bits = w->bits, bytes = bits / 8, ok = 1;
    long n = (long)frames * w->channels, at = 0;
    if (frames < 0 || n > (UINT32_MAX - 36 - w->bytes) / bytes) return -1;
    w->bytes += (uint32_t)(n * bytes);
    unsigned char buf[4096 * 4];
    while (ok && at < n) {
        int k = 0;
        for (; k < 4096 && at < n; k++, at++) {
            float x = samples[at];
            if (bits == 32) {
                memcpy(buf + k * 4, &x, 4);
                continue;
            }
            x = x > 1 ? 1 : x < -1 ? -1 : x;
            int32_t q = (int32_t)lrintf(x * (bits == 24 ? 8388607.0f : 32767.0f));
            for (int b = 0; b < bytes; b++) buf[k * bytes + b] = (unsigned char)(q >> (8 * b));
        }
        ok = fwrite(buf, (size_t)bytes, (size_t)k, f) == (size_t)k;
        if (ok) ok = save_progress_wrote(f, (long)k * bytes, 0);
    }
    return ok ? 0 : -1;
}

int wav_save(const char *path, const struct sample *s, int bits) {
    struct wav_writer w;
    if (wav_begin(&w, path, s->channels, s->rate, bits)) return -1;
    return wav_finish(&w, wav_append(&w, s->data, s->frames) == 0);
}
