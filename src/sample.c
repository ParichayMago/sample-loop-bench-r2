#include "sample.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SMPL_HEADER 36
#define SMPL_LOOP 24
#define INST_SIZE 7 /* key, fine tuning, gain, low and high key, low and high velocity */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void set_err(char **err, const char *fmt, ...)
{
    if (!err)
        return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    *err = strdup(buf);
}

typedef struct {
    const uint8_t *body;
    size_t size;
    char id[4];
} Chunk;

/* Steps through RIFF chunks; a chunk running past the end of the file is cut short. */
static bool next_chunk(const uint8_t *raw, size_t len, size_t *off, Chunk *c)
{
    if (*off + 8 > len)
        return false;
    memcpy(c->id, raw + *off, 4);
    size_t size = rd32(raw + *off + 4);
    size_t avail = len - *off - 8;
    c->body = raw + *off + 8;
    c->size = size < avail ? size : avail;
    *off += 8 + c->size + (c->size & 1);
    return true;
}

static void build_peaks(Sample *s)
{
    for (int c = 0; c < s->channels; c++) {
        for (int l = 0; l < PEAK_LEVELS; l++) {
            PeakLevel *pl = &s->peaks[c][l];
            int64_t src_n = l ? s->peaks[c][l - 1].n : s->frames;
            pl->block = l ? s->peaks[c][l - 1].block * PEAK_FACTOR : PEAK_FACTOR;
            pl->n = (src_n + PEAK_FACTOR - 1) / PEAK_FACTOR;
            pl->mn = malloc(sizeof(float) * (size_t)(pl->n ? pl->n : 1));
            pl->mx = malloc(sizeof(float) * (size_t)(pl->n ? pl->n : 1));
            for (int64_t i = 0; i < pl->n; i++) {
                int64_t a = i * PEAK_FACTOR, b = a + PEAK_FACTOR;
                if (b > src_n)
                    b = src_n;
                float mn = INFINITY, mx = -INFINITY;
                for (int64_t j = a; j < b; j++) {
                    float lo = l ? s->peaks[c][l - 1].mn[j] : s->ch[c][j];
                    float hi = l ? s->peaks[c][l - 1].mx[j] : s->ch[c][j];
                    if (lo < mn) mn = lo;
                    if (hi > mx) mx = hi;
                }
                pl->mn[i] = mn;
                pl->mx[i] = mx;
            }
        }
    }
}

Sample *sample_load(const char *path, char **err)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, "Could not open the file: %s", strerror(errno));
        return NULL;
    }
    uint8_t *raw = NULL;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0)
        len = ftell(f);
    if (len < 0 || fseek(f, 0, SEEK_SET) != 0) {
        set_err(err, "Could not read the file.");
        fclose(f);
        return NULL;
    }
    raw = malloc((size_t)len + 1);
    if (!raw || fread(raw, 1, (size_t)len, f) != (size_t)len) {
        set_err(err, raw ? "Could not read the file." : "The file is too large to load.");
        free(raw);
        fclose(f);
        return NULL;
    }
    fclose(f);

    if (len < 12 || memcmp(raw, "RIFF", 4) != 0 || memcmp(raw + 8, "WAVE", 4) != 0) {
        set_err(err, "This is not a WAV file.");
        free(raw);
        return NULL;
    }

    int tag = 0, channels = 0, rate = 0, bits = 0;
    const uint8_t *data = NULL;
    size_t data_size = 0;
    bool has_fmt = false, has_loop = false, has_root = false;
    uint32_t smpl_start = 0, smpl_end = 0, smpl_root = 0;
    int key_low = 0, key_high = 127;
    bool has_keys = false, seen_inst = false;

    size_t off = 12;
    Chunk c;
    while (next_chunk(raw, (size_t)len, &off, &c)) {
        if (!memcmp(c.id, "fmt ", 4) && c.size >= 16) {
            tag = rd16(c.body);
            channels = rd16(c.body + 2);
            rate = (int)rd32(c.body + 4);
            bits = rd16(c.body + 14);
            if (tag == 0xFFFE && c.size >= 26)
                tag = rd16(c.body + 24);
            has_fmt = true;
        } else if (!memcmp(c.id, "data", 4) && !data) {
            data = c.body;
            data_size = c.size;
        } else if (!memcmp(c.id, "smpl", 4) && c.size >= SMPL_HEADER) {
            smpl_root = rd32(c.body + 12);
            has_root = smpl_root <= 127;
            if (c.size >= SMPL_HEADER + SMPL_LOOP && rd32(c.body + 28) >= 1) {
                smpl_start = rd32(c.body + SMPL_HEADER + 8);
                smpl_end = rd32(c.body + SMPL_HEADER + 12);
                has_loop = true;
            }
        } else if (!memcmp(c.id, "inst", 4) && c.size >= INST_SIZE && !seen_inst) {
            seen_inst = true;
            key_low = c.body[3];
            key_high = c.body[4];
            has_keys = key_low <= key_high && key_high <= 127;
        }
    }

    bool is_int = tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    bool is_float = tag == 3 && (bits == 32 || bits == 64);
    if (!has_fmt || !data) {
        set_err(err, "This WAV file is missing its audio data.");
        free(raw);
        return NULL;
    }
    if ((!is_int && !is_float) || channels < 1 || rate < 1) {
        set_err(err, "This WAV encoding is not supported (format %d, %d-bit). "
                     "Uncompressed PCM and float WAV files can be opened.", tag, bits);
        free(raw);
        return NULL;
    }

    int bytes = bits / 8;
    int64_t frames = (int64_t)(data_size / ((size_t)bytes * (size_t)channels));
    if (frames < 16) {
        set_err(err, "This file contains no audio to loop.");
        free(raw);
        return NULL;
    }

    Sample *s = calloc(1, sizeof *s);
    s->path = strdup(path);
    s->rate = rate;
    s->file_channels = channels;
    s->channels = channels > 2 ? 2 : channels;
    s->frames = frames;
    s->raw = raw;
    s->raw_len = (size_t)len;
    for (int k = 0; k < s->channels; k++)
        s->ch[k] = malloc(sizeof(float) * (size_t)frames);

    for (int64_t i = 0; i < frames; i++) {
        const uint8_t *p = data + (size_t)i * (size_t)bytes * (size_t)channels;
        for (int k = 0; k < s->channels; k++, p += bytes) {
            float v;
            if (is_float && bits == 32) {
                memcpy(&v, p, 4);
            } else if (is_float) {
                double d;
                memcpy(&d, p, 8);
                v = (float)d;
            } else if (bits == 8) {
                v = (p[0] - 128) / 128.0f;
            } else if (bits == 16) {
                v = (int16_t)rd16(p) / 32768.0f;
            } else if (bits == 24) {
                int32_t x = (int32_t)(p[0] | p[1] << 8 | (uint32_t)p[2] << 16);
                if (x & 0x800000)
                    x -= 0x1000000;
                v = x / 8388608.0f;
            } else {
                v = (float)((int32_t)rd32(p) / 2147483648.0);
            }
            if (!isfinite(v))
                v = 0;
            s->ch[k][i] = v;
        }
    }

    if (s->channels == 1) {
        s->mix = s->ch[0];
    } else {
        s->mix = malloc(sizeof(float) * (size_t)frames);
        for (int64_t i = 0; i < frames; i++)
            s->mix[i] = 0.5f * (s->ch[0][i] + s->ch[1][i]);
    }

    if (has_loop && smpl_start < smpl_end && (int64_t)smpl_start < frames - 1) {
        s->has_loop = true;
        s->loop_start = smpl_start;
        s->loop_end = (int64_t)smpl_end + 1; /* smpl stores the last frame played */
        if (s->loop_end > frames)
            s->loop_end = frames;
    }
    s->has_root = has_root;
    s->root_note = has_root ? (int)smpl_root : 60;
    s->has_keys = has_keys;
    s->key_low = has_keys ? key_low : 0;
    s->key_high = has_keys ? key_high : 127;

    build_peaks(s);
    return s;
}

void sample_free(Sample *s)
{
    if (!s)
        return;
    for (int c = 0; c < s->channels; c++) {
        for (int l = 0; l < PEAK_LEVELS; l++) {
            free(s->peaks[c][l].mn);
            free(s->peaks[c][l].mx);
        }
    }
    if (s->mix != s->ch[0])
        free(s->mix);
    free(s->ch[0]);
    free(s->ch[1]);
    free(s->raw);
    free(s->path);
    free(s);
}

static bool put(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }

bool sample_save(const Sample *s, const char *path, int64_t loop_start, int64_t loop_end,
                 int root_note, int key_low, int key_high, char **err)
{
    root_note = root_note < 0 ? 0 : root_note > 127 ? 127 : root_note;
    key_low = key_low < 0 ? 0 : key_low > 127 ? 127 : key_low;
    key_high = key_high < key_low ? key_low : key_high > 127 ? 127 : key_high;

    /* Keep the rest of the file's own smpl header (tuning) when it has one. */
    uint8_t smpl[SMPL_HEADER + SMPL_LOOP];
    memset(smpl, 0, sizeof smpl);
    wr32(smpl + 8, (uint32_t)(1000000000.0 / s->rate + 0.5));

    /* The keys the note is played on go in an inst chunk, which is where
     * samplers read them. A file that has one keeps it, with its tuning, gain
     * and velocities; a file that has none is given one once the keys are
     * fewer than all of them. */
    uint8_t inst[INST_SIZE + 1] = {0, 0, 0, 0, 127, 1, 127, 0};
    bool had_inst = false;

    uint64_t total = 4;
    size_t off = 12;
    Chunk c;
    while (next_chunk(s->raw, s->raw_len, &off, &c)) {
        if (!memcmp(c.id, "smpl", 4)) {
            if (c.size >= SMPL_HEADER)
                memcpy(smpl, c.body, SMPL_HEADER);
        } else if (!memcmp(c.id, "inst", 4) && (had_inst || c.size < INST_SIZE)) {
            /* A second one, or one cut short: not kept. */
        } else {
            had_inst = had_inst || !memcmp(c.id, "inst", 4);
            total += 8 + c.size + (c.size & 1);
        }
    }
    bool add_inst = !had_inst && (key_low > 0 || key_high < 127);
    inst[0] = (uint8_t)root_note;
    inst[3] = (uint8_t)key_low;
    inst[4] = (uint8_t)key_high;
    if (add_inst)
        total += 8 + sizeof inst;
    wr32(smpl + 12, (uint32_t)root_note);
    wr32(smpl + 28, 1); /* one loop */
    wr32(smpl + 32, 0); /* no sampler-specific data */
    wr32(smpl + SMPL_HEADER + 8, (uint32_t)loop_start);
    wr32(smpl + SMPL_HEADER + 12, (uint32_t)(loop_end - 1));
    total += 8 + sizeof smpl;
    if (total > 0xFFFFFFFFu) {
        set_err(err, "The file is too large to save as WAV.");
        return false;
    }

    size_t plen = strlen(path);
    char *tmp = malloc(plen + 16);
    snprintf(tmp, plen + 16, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    FILE *f = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!f) {
        set_err(err, "Could not write to that location: %s", strerror(errno));
        if (fd >= 0) {
            close(fd);
            unlink(tmp);
        }
        free(tmp);
        return false;
    }

    uint8_t hdr[12], ch[8];
    static const uint8_t pad = 0;
    memcpy(hdr, "RIFF", 4);
    wr32(hdr + 4, (uint32_t)total);
    memcpy(hdr + 8, "WAVE", 4);
    bool ok = put(f, hdr, 12);
    off = 12;
    bool put_inst = false;
    while (ok && next_chunk(s->raw, s->raw_len, &off, &c)) {
        bool is_inst = !memcmp(c.id, "inst", 4);
        if (!memcmp(c.id, "smpl", 4) || (is_inst && (put_inst || c.size < INST_SIZE)))
            continue;
        memcpy(ch, c.id, 4);
        wr32(ch + 4, (uint32_t)c.size);
        ok = put(f, ch, 8);
        if (is_inst) {
            /* The file's own, with the root and the keys set in it. */
            const uint8_t head[5] = {inst[0], c.body[1], c.body[2], inst[3], inst[4]};
            ok = ok && put(f, head, sizeof head) && put(f, c.body + 5, c.size - 5);
            put_inst = true;
        } else {
            ok = ok && put(f, c.body, c.size);
        }
        ok = ok && (!(c.size & 1) || put(f, &pad, 1));
    }
    memcpy(ch, "smpl", 4);
    wr32(ch + 4, sizeof smpl);
    ok = ok && put(f, ch, 8) && put(f, smpl, sizeof smpl);
    if (add_inst) {
        memcpy(ch, "inst", 4);
        wr32(ch + 4, INST_SIZE);
        ok = ok && put(f, ch, 8) && put(f, inst, sizeof inst);
    }

    struct stat st;
    mode_t mode;
    if (stat(path, &st) == 0) {
        mode = st.st_mode & 0777;
    } else {
        mode_t um = umask(0);
        umask(um);
        mode = 0666 & ~um;
    }
    fchmod(fileno(f), mode);
    if (fclose(f) != 0)
        ok = false;
    if (ok && rename(tmp, path) != 0)
        ok = false;
    if (!ok) {
        set_err(err, "Could not save the file: %s", strerror(errno));
        unlink(tmp);
    }
    free(tmp);
    return ok;
}

bool sample_peaks(const Sample *s, int c, int64_t a, int64_t b, float *mn, float *mx)
{
    if (a < 0) a = 0;
    if (b > s->frames) b = s->frames;
    if (a >= b)
        return false;

    const float *lo = s->ch[c], *hi = s->ch[c];
    int64_t i0 = a, i1 = b;
    for (int l = PEAK_LEVELS - 1; l >= 0; l--) {
        const PeakLevel *pl = &s->peaks[c][l];
        if (pl->block * 4 <= b - a) {
            lo = pl->mn;
            hi = pl->mx;
            i0 = a / pl->block;
            i1 = (b + pl->block - 1) / pl->block;
            if (i1 > pl->n) i1 = pl->n;
            break;
        }
    }
    float vmin = lo[i0], vmax = hi[i0];
    for (int64_t i = i0 + 1; i < i1; i++) {
        if (lo[i] < vmin) vmin = lo[i];
        if (hi[i] > vmax) vmax = hi[i];
    }
    *mn = vmin;
    *mx = vmax;
    return true;
}

static bool is_zero(const Sample *s, int64_t i)
{
    return i > 0 && i < s->frames && s->mix[i - 1] < 0 && s->mix[i] >= 0;
}

int64_t sample_zero_near(const Sample *s, int64_t pos, int64_t radius, int64_t lo, int64_t hi)
{
    for (int64_t d = 0; d <= radius; d++) {
        int64_t r = pos + d, l = pos - d;
        bool r_ok = r >= lo && r <= hi, l_ok = l >= lo && l <= hi;
        if (!r_ok && !l_ok)
            break;
        if (l_ok && is_zero(s, l))
            return l;
        if (r_ok && is_zero(s, r))
            return r;
    }
    return -1;
}

int64_t sample_zero_step(const Sample *s, int64_t pos, int dir, int64_t lo, int64_t hi)
{
    for (int64_t i = pos + dir; i >= lo && i <= hi; i += dir)
        if (is_zero(s, i))
            return i;
    return -1;
}

double sample_match(const Sample *s, int64_t loop_start, int64_t loop_end, int64_t span)
{
    int64_t before = span < loop_start ? span : loop_start;
    int64_t after = span - before;
    if (after > s->frames - loop_end) after = s->frames - loop_end;
    if (span <= 0 || before + after < span)
        return -1;
    double both = 0, apart = 0;
    for (int c = 0; c < s->channels; c++) {
        const float *a = s->ch[c] + loop_end, *b = s->ch[c] + loop_start;
        for (int64_t i = -before; i < after; i++) {
            double d = (double)a[i] - b[i];
            both += (double)a[i] * a[i] + (double)b[i] * b[i];
            apart += d * d;
        }
    }
    if (both <= 0)
        return 1; /* silence matches silence */
    double m = 1 - sqrt(apart / both);
    return m > 0 ? m : 0;
}

double sample_pitch(const Sample *s)
{
    /* A stretch from the middle of the sustained part, a tenth of a second
     * long, against itself taken later and later, as far as the cycle of a
     * note of 25 Hz. */
    int64_t ls, le;
    sample_default_loop(s, &ls, &le);
    int64_t reach = s->rate / 25, n = s->rate / 10;
    if (reach > s->frames / 3) reach = s->frames / 3;
    if (n > s->frames - reach - 1) n = s->frames - reach - 1;
    int64_t from = (ls + le) / 2 - (n + reach) / 2;
    if (from > s->frames - n - reach - 1) from = s->frames - n - reach - 1;
    if (from < 0) from = 0;
    if (reach < 4 || n < 16)
        return 0;

    /* How alike the two are at each lag, from 1 for the same wave down to
     * -1: twice their product next to the size of the two together. */
    const float *x = s->mix + from;
    double *like = malloc(sizeof(double) * (size_t)(reach + 1));
    double aa = 0, bb = 0;
    for (int64_t i = 0; i < n; i++)
        aa += (double)x[i] * x[i];
    bb = aa;
    for (int64_t lag = 0; lag <= reach; lag++) {
        double ab = 0;
        for (int64_t i = 0; i < n; i++)
            ab += (double)x[i] * x[i + lag];
        like[lag] = aa + bb > 0 ? 2 * ab / (aa + bb) : 0;
        bb += (double)x[n + lag] * x[n + lag] - (double)x[lag] * x[lag];
    }

    /* The wave repeats at each of its cycles, at two of them, at three: the
     * first lag that is about as good as the best is one cycle. Lags before
     * the two have first come apart are the wave against itself. */
    int64_t lag = 1, pick = 0;
    double best = 0;
    while (lag < reach && like[lag] > 0) lag++;
    for (int64_t i = lag; i < reach; i++)
        if (like[i] > best) best = like[i];
    for (int64_t i = lag; i < reach && best >= 0.6; i++) {
        if (like[i] >= 0.9 * best && like[i] >= like[i - 1] && like[i] >= like[i + 1]) {
            pick = i;
            break;
        }
    }
    double hz = 0;
    if (pick) {
        double before = like[pick - 1], after = like[pick + 1];
        double bend = before - 2 * like[pick] + after;
        hz = s->rate / ((double)pick + (bend < 0 ? 0.5 * (before - after) / bend : 0));
    }
    free(like);
    return hz;
}

void sample_default_loop(const Sample *s, int64_t *loop_start, int64_t *loop_end)
{
    int64_t a = 0, b = s->frames;

    /* Find the sustained part: the stretch where the level stays above half its peak. */
    int64_t win = s->rate / 100 > 0 ? s->rate / 100 : 1;
    int64_t nw = s->frames / win;
    if (nw >= 8) {
        double *env = malloc(sizeof(double) * (size_t)nw);
        double peak = 0;
        for (int64_t w = 0; w < nw; w++) {
            double acc = 0;
            for (int64_t i = w * win; i < (w + 1) * win; i++)
                acc += (double)s->mix[i] * s->mix[i];
            env[w] = sqrt(acc / (double)win);
            if (env[w] > peak) peak = env[w];
        }
        if (peak > 0) {
            int64_t first = 0, last = nw - 1;
            while (first < nw && env[first] < 0.5 * peak) first++;
            while (last > first && env[last] < 0.5 * peak) last--;
            a = first * win;
            b = (last + 1) * win;
        }
        free(env);
    }

    int64_t span = b - a;
    int64_t ls = a + span / 4, le = b - span / 4;
    if (le - ls < 2) {
        ls = 0;
        le = s->frames;
    }
    int64_t radius = s->rate / 20;
    int64_t z = sample_zero_near(s, ls, radius, 0, le - 2);
    if (z >= 0) ls = z;
    z = sample_zero_near(s, le, radius, ls + 2, s->frames);
    if (z >= 0) le = z;
    *loop_start = ls;
    *loop_end = le;
}
